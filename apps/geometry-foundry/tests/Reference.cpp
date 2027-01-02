#include "Reference.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <set>
#include <sstream>
#include <string>
#include <utility>

namespace origo::foundry::test
{
    namespace
    {
        using core::Require;

        // Evaluate the recorded counter specification separately from the generator.
        double Sample(uint64_t seed, CandidateKey key, uint32_t channel, uint32_t sample)
        {
            uint64_t state = 0;
            for (const uint64_t input : {seed, uint64_t{key.emitter}, key.emission,
                                         uint64_t{key.ordinal}, (uint64_t{channel} << 32) + sample})
            {
                state ^= input;
                state += 0x9e3779b97f4a7c15ull;
                state ^= state >> 30;
                state *= 0xbf58476d1ce4e5b9ull;
                state ^= state >> 27;
                state *= 0x94d049bb133111ebull;
                state ^= state >> 31;
            }
            return std::ldexp(static_cast<double>(state >> 11), -53);
        }

        // Check signs independently of the simulation's floating-point filter and FMA.
        // Each set bit adds its signed integer tick weight at that power of two.
        // Split 64-bit weights into two halves so four terms plus carry fit in int64_t.
        int FlightSign(std::initializer_list<std::pair<double, uint64_t>> terms)
        {
            constexpr int kLow =
                std::numeric_limits<double>::min_exponent - std::numeric_limits<double>::digits;
            constexpr int kHalf = std::numeric_limits<uint32_t>::digits;
            constexpr int kHigh = std::numeric_limits<double>::max_exponent + kHalf;
            std::array<int64_t, kHigh - kLow> bits{};
            int first = kHigh;
            int last = kLow;
            for (const auto& [value, weight] : terms)
            {
                int exponent;
                double fraction = std::frexp(value, &exponent);
                while (fraction != 0)
                {
                    const auto digit = static_cast<int64_t>(fraction * 2);
                    fraction = fraction * 2 - static_cast<double>(digit);
                    --exponent;
                    bits[exponent - kLow] += digit * static_cast<uint32_t>(weight);
                    bits[exponent - kLow + kHalf] += digit * static_cast<int64_t>(weight >> kHalf);
                    first = std::min(first, exponent);
                    last = std::max(last, exponent + kHalf);
                }
            }
            int64_t carry = 0;
            bool remainder = false;
            for (int i = first; i <= last; ++i)
            {
                const auto total = bits[i - kLow] + carry;
                remainder |= (total & 1) != 0;
                carry = total >> 1;
            }
            return carry < 0 ? -1 : static_cast<int>(carry > 0 || remainder);
        }

        struct Life
        {
            CandidateKey key;
            Tick birth;
            uint64_t configuration;
            Payload payload;
            glm::dvec3 start;
            glm::dvec3 speed;
            double yaw;
            double spin;
            Shape shape;
            uint32_t material;

            glm::dvec3 Position(Tick tick, uint32_t rate) const
            {
                const double age = static_cast<double>(tick - birth) / rate;
                auto average = speed;
                average.y -= payload.gravity * age / 2;
                return start + age * average;
            }
        };

        Life Predict(uint64_t seed, CandidateKey key, Tick tick, uint64_t version, Payload p)
        {
            constexpr uint32_t kPosition = 1, kVelocity = 2, kShape = 3, kMaterial = 4,
                               kRotation = 5;
            glm::dvec3 origin = p.origin;
            glm::dvec3 velocity = p.velocity;
            for (int axis = 0; axis < 3; ++axis)
            {
                const auto i = static_cast<uint32_t>(axis);
                origin[axis] += p.spread * (Sample(seed, key, kPosition, i) - 0.5) * 2;
                velocity[axis] += p.speedSpread * (Sample(seed, key, kVelocity, i) - 0.5) * 2;
            }
            constexpr Shape kMixed[]{Shape::Cube, Shape::Sphere, Shape::Cylinder, Shape::Torus};
            const auto shape = p.shape == Shape::Mixed
                                   ? kMixed[static_cast<int>(4 * Sample(seed, key, kShape, 0))]
                                   : p.shape;
            const auto material =
                p.randomMaterial ? static_cast<uint32_t>(4 * Sample(seed, key, kMaterial, 0)) : 0u;
            return {key,
                    tick,
                    version,
                    p,
                    origin,
                    velocity,
                    p.randomYaw ? 2 * std::numbers::pi * Sample(seed, key, kRotation, 0) : 0.,
                    p.spin * (2 * Sample(seed, key, kRotation, 1) - 1),
                    shape,
                    material};
        }

        void CheckPose(const Life& life, const Object& actual, Tick tick, uint32_t hz)
        {
            constexpr double kTolerance = 1e-11;
            const double halfAngle =
                life.spin * static_cast<double>(tick - life.birth) / (2.0 * hz);
            const double c = std::cos(halfAngle);
            const double s = std::sin(halfAngle);
            const double cy = std::cos(life.yaw / 2);
            const double sy = std::sin(life.yaw / 2);
            const glm::dquat expected{c * cy, s * cy, c * sy, s * sy};
            Require(
                actual.key == life.key && actual.birth == life.birth &&
                    actual.configuration == life.configuration && actual.shape == life.shape &&
                    actual.material == life.material && actual.lifetime == life.payload.lifetime &&
                    actual.size == life.payload.size && actual.gravity == life.payload.gravity &&
                    actual.radius == life.payload.radius,
                "Identity or payload");
            Require(glm::length(actual.current.position - life.Position(tick, hz)) < kTolerance &&
                        glm::length(actual.velocity - life.speed) < kTolerance &&
                        glm::length(actual.current.orientation - expected) < kTolerance,
                    "Trajectory or rotation");
        }

        struct Source
        {
            uint64_t batch = 0;
            uint64_t version = 0;
            Payload payload;
            uint32_t rate = 0;
            uint64_t accumulated = 0;
        };

        // Keep births in ID order and derive the running count from the integral of rate.
        // No compact storage, reverse table or production trajectory operations.
        struct Reference
        {
            std::map<ObjectId, Life> live;
            std::map<uint32_t, Source> sources;
            ObjectId allocated = 0;
            uint64_t refused = 0;
            uint64_t lastEvent = 0;

            void Check(const Recording& input, Tick tick, const World& world,
                       const Changes& changes)
            {
                const auto [hz, capacity, seed, budget] = input.GetStart();
                const auto previous = live.size();
                std::map<uint32_t, std::vector<Life>> pending;
                std::set<uint32_t> cleared;
                const auto request = [&](uint32_t id, uint64_t count)
                {
                    auto& source = sources[id];
                    ++source.batch;
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        pending[id].push_back(Predict(seed, {id, source.batch, i}, tick,
                                                      source.version, source.payload));
                    }
                };
                for (const auto& event : input.GetEvents())
                {
                    if (event.tick != tick)
                    {
                        continue;
                    }
                    lastEvent = event.serial;
                    auto& source = sources[event.emitter];
                    if (std::holds_alternative<Clear>(event.action))
                    {
                        cleared.insert(event.emitter);
                    }
                    if (const auto* payload = std::get_if<Payload>(&event.action))
                    {
                        source.payload = *payload;
                        source.version = event.serial;
                    }
                    if (const auto* rate = std::get_if<Rate>(&event.action))
                    {
                        source.rate = rate->perSecond;
                        if (!source.rate)
                        {
                            source.accumulated = 0;
                        }
                    }
                    if (const auto* burst = std::get_if<Burst>(&event.action))
                    {
                        request(event.emitter, burst->count);
                    }
                }
                for (auto& [id, source] : sources)
                {
                    const auto before = source.accumulated / hz;
                    source.accumulated += source.rate;
                    if (source.accumulated / hz != before)
                    {
                        request(id, source.accumulated / hz - before);
                    }
                    const auto& emitter = world.emitters.at(id);
                    Require(emitter.emissions == source.batch &&
                                emitter.configuration == source.version &&
                                emitter.rate == source.rate &&
                                emitter.remainder == source.accumulated % hz,
                            "Emission progress");
                }

                size_t removed = 0;
                for (auto it = live.begin(); it != live.end();)
                {
                    const auto& [id, life] = *it;
                    const auto age = tick - life.birth;
                    const auto& p = life.payload;
                    const bool clear = cleared.contains(life.key.emitter);
                    const uint64_t rate = hz;
                    const bool descending =
                        FlightSign({{life.speed.y, rate}, {-p.gravity, age}}) < 0;
                    const bool hit = descending && FlightSign({{2 * life.start.y, rate * rate},
                                                               {-2 * p.radius, rate * rate},
                                                               {2 * life.speed.y, age * rate},
                                                               {-p.gravity, age * age}}) <= 0;
                    if (!clear && !hit && (!p.lifetime || age < p.lifetime))
                    {
                        ++it;
                        continue;
                    }
                    const auto& death = changes.deaths.at(removed++);
                    const auto reason = clear
                                            ? DeathReason::Clear
                                            : (hit ? DeathReason::Contact : DeathReason::Lifetime);
                    Require(death.id == id && death.reason == reason && world.Find(id) == nullptr &&
                                glm::length(death.position -
                                            life.Position(clear ? tick - 1 : tick, hz)) < 1e-11,
                            "Death ID, reason or position");
                    it = live.erase(it);
                }

                size_t seen = 0;
                size_t births = 0;
                for (const auto& group : pending)
                {
                    for (const auto& life : group.second)
                    {
                        const auto& result = changes.candidates.at(seen++);
                        Require(result.key == life.key &&
                                    result.configuration == life.configuration,
                                "Candidate order or configuration");
                        if (live.size() == capacity)
                        {
                            Require(!result.accepted, "Capacity rejection");
                            ++refused;
                        }
                        else
                        {
                            ++births;
                            live.emplace(++allocated, life);
                            Require(allocated == result.accepted, "Allocated ID");
                        }
                    }
                }
                Require(seen <= budget && seen == changes.candidates.size() &&
                            changes.deaths.size() == removed &&
                            previous + births - removed == live.size() &&
                            live.size() == world.active.size() &&
                            world.indices.size() == live.size() && allocated == world.births &&
                            allocated - live.size() == world.deaths && refused == world.rejected &&
                            world.lastEvent == lastEvent && world.tick == tick,
                        "Conservation or event cursor");
                for (const auto& [id, life] : live)
                {
                    const auto* object = world.Find(id);
                    Require(object && object->id == id, "Reverse lookup");
                    CheckPose(life, *object, tick, hz);
                }
            }
        };
    }

    void CheckAgainstReference(const Recording& input)
    {
        Reference reference;
        Replay replay(input);
        World reordered(input.GetStart());
        for (Tick tick = 1; tick <= input.GetEnd(); ++tick)
        {
            try
            {
                const auto changes = replay.Step();
                reference.Check(input, tick, replay.GetWorld(), changes);

                // Perturb the actual production step's input without an alternate simulation mode.
                std::ranges::reverse(reordered.active);
                for (size_t i = 0; i < reordered.active.size(); ++i)
                {
                    reordered.indices.at(reordered.active[i].id) = i;
                }
                std::vector<Event> events;
                for (const auto& event : input.GetEvents())
                {
                    if (event.tick == tick)
                    {
                        events.push_back(event);
                    }
                }
                const auto other = reordered.Step(events);
                std::ostringstream expected;
                std::ostringstream actual;
                WriteCheckpoint(expected, replay.GetWorld(), changes);
                WriteCheckpoint(actual, reordered, other);
                Require(expected.str() == actual.str(), "Storage order affected checkpoint");
                for (const auto& object : reordered.active)
                {
                    Require(reordered.Find(object.id) == &object, "Stale index after relocation");
                }
            }
            catch (const std::exception& error)
            {
                throw std::runtime_error("Tick " + std::to_string(tick) + " " + error.what());
            }
        }
    }
}
