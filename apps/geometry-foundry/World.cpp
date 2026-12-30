#include "World.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <numbers>
#include <set>
#include <utility>

namespace origo::foundry
{
    namespace
    {
        using core::Require;

        // Independent counter samples. The constants and channel numbers are part of the recipe.
        enum class Channel : uint64_t
        {
            Position = 1,
            Velocity = 2,
            Shape = 3,
            Material = 4,
            Rotation = 5
        };

        uint64_t Mix(uint64_t value)
        {
            // SplitMix64 finalizer with a nonzero increment even for the all-zero prefix.
            value += 0x9e3779b97f4a7c15ull;
            value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
            value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
            return value ^ (value >> 31);
        }

        Object Spawn(uint64_t seed, CandidateKey key, ObjectId id, Tick tick,
                     uint64_t configuration, const Payload& p)
        {
            const auto prefix = Mix(Mix(Mix(Mix(seed) ^ key.emitter) ^ key.emission) ^ key.ordinal);
            const auto sample = [&](Channel channel, uint32_t index)
            {
                const auto counter = (static_cast<uint64_t>(channel) << 32) | index;
                const auto bits = Mix(prefix ^ counter);
                return static_cast<double>(bits >> 11) * 0x1p-53;
            };
            const auto offset = [&](Channel channel)
            {
                return 2.0 *
                           glm::dvec3(sample(channel, 0), sample(channel, 1), sample(channel, 2)) -
                       1.0;
            };
            constexpr Shape kShapes[]{Shape::Cube, Shape::Sphere, Shape::Cylinder, Shape::Torus};
            constexpr uint32_t kColors = 4;
            const auto shape =
                p.shape == Shape::Mixed
                    ? kShapes[static_cast<size_t>(sample(Channel::Shape, 0) * std::size(kShapes))]
                    : p.shape;
            const auto material =
                p.randomMaterial ? static_cast<uint32_t>(sample(Channel::Material, 0) * kColors)
                                 : 0u;
            const auto velocity = p.velocity + p.speedSpread * offset(Channel::Velocity);
            const auto yaw = p.randomYaw ? sample(Channel::Rotation, 0) * 2 * std::numbers::pi : 0.;
            const Pose initial{p.origin + p.spread * offset(Channel::Position),
                               glm::angleAxis(yaw, glm::dvec3(0, 1, 0))};
            const double spin = p.spin * (2 * sample(Channel::Rotation, 1) - 1);
            return {id,      key,      configuration, tick,     p.lifetime,
                    shape,   material, p.size,        p.radius, p.gravity,
                    initial, velocity, {1, 0, 0},     spin,     initial};
        }

        struct Batch
        {
            uint64_t emission;
            uint64_t configuration;
            Payload payload;
            uint32_t count;
        };

        // Evaluate the sign of 2*h*h*(height - radius) at integer age n, with h in Hz.
        // Scaling by integers keeps even subnormal inputs on the binary64 grid. The input
        // and tick bounds keep all products finite. Only ambiguous heights need this path.
        bool ResolveContactBoundary(Object& object, double n, double h)
        {
            // Four triple products, each split into at most four exact parts by FMA.
            // TwoSum carries every addition residual, smallest first (as in Math.h).
            std::array<double, 4 * 4> parts{};
            size_t count = 0;
            const auto add = [&](double value)
            {
                size_t kept = 0;
                for (size_t i = 0; i < count; ++i)
                {
                    const double term = parts[i];
                    const double sum = value + term;
                    const double rounded = sum - value;
                    const double residual = (value - (sum - rounded)) + (term - rounded);
                    if (residual != 0)
                    {
                        parts[kept++] = residual;
                    }
                    value = sum;
                }
                if (value != 0)
                {
                    parts[kept++] = value;
                }
                count = kept;
            };
            const auto product = [&](double value, double a, double b)
            {
                const double high = value * a;
                for (const double factor : {std::fma(value, a, -high), high})
                {
                    const double rounded = factor * b;
                    add(std::fma(factor, b, -rounded));
                    add(rounded);
                }
            };
            product(object.initial.position.y, 2 * h, h);
            product(-object.radius, 2 * h, h);
            product(object.velocity.y, 2 * h, n);
            product(-object.gravity, n, n);
            if (count == 0)
            {
                // Exact equality is also representable in the death checkpoint.
                object.current.position.y = object.radius;
                return true;
            }
            return parts[count - 1] < 0;
        }

        bool ResolveGroundContact(Object& object, double age, double hz)
        {
            const double vy = object.velocity.y;
            const double g = object.gravity;
            const double launch = vy * hz;
            const double fall = g * age;
            // Rounded products preserve ordering except on ties. Resolve those using
            // the exact residuals so zero velocity at the apex never counts as descent.
            if (launch > fall || (launch == fall &&
                                  (g == 0 || std::fma(vy, hz, -launch) >= std::fma(g, age, -fall))))
            {
                return false;
            }

            // Clear the time denominator before comparing heights. Each term passes
            // through at most four roundings. Allow for rounding of the scale too.
            // This filter only selects the exact path, it never widens the radius.
            const double y = object.initial.position.y;
            const double gap = (y - object.radius) * (2 * hz) * hz + (2 * launch - fall) * age;
            const double scale =
                (std::abs(y) + object.radius) * (2 * hz) * hz + (2 * std::abs(launch) + fall) * age;
            constexpr double kRoundoff = 4 * std::numeric_limits<double>::epsilon();
            if (std::abs(gap) > kRoundoff * scale)
            {
                return gap < 0;
            }
            return ResolveContactBoundary(object, age, hz);
        }

        bool IsInRange(double value)
        {
            // Bound inputs to the finite FP32 range. Even at the last tick, trajectory
            // intermediates (including squared time) then fit in double.
            return std::abs(value) <= std::numeric_limits<float>::max();
        }
    }

    void Validate(const Event& event)
    {
        Require(event.serial != 0 && event.tick != 0, "Event serial and tick must be positive");
        if (const auto* p = std::get_if<Payload>(&event.action))
        {
            Require(p->shape >= Shape::Plane && p->shape <= Shape::Mixed, "Unknown shape");
            for (auto v : {p->origin.x, p->origin.y, p->origin.z, p->velocity.x, p->velocity.y,
                           p->velocity.z, p->size, p->radius, p->gravity, p->spread, p->speedSpread,
                           p->spin})
            {
                Require(IsInRange(v), "Nonfinite or out-of-range emitter parameter");
            }
            Require(p->size > 0 && p->radius > 0 && p->gravity >= 0 && p->spread >= 0 &&
                        p->speedSpread >= 0 && p->spin >= 0,
                    "Invalid size, radius, gravity or distribution");
        }
        if (const auto* burst = std::get_if<Burst>(&event.action))
        {
            Require(burst->count > 0, "Empty burst");
        }
    }

    World::World(Start input) : start(input)
    {
        Require(start.tickRate && start.candidateBudget, "Missing tick rate or candidate budget");
    }

    const Object* World::Find(ObjectId id) const
    {
        const auto it = indices.find(id);
        return it == indices.end() ? nullptr : &active[it->second];
    }

    Changes World::Step(std::span<const Event> events)
    {
        // At most UINT32_MAX candidates per tick for UINT32_MAX ticks. This also
        // bounds every cumulative counter, emission serial and object ID below 2^64.
        Require(tick < std::numeric_limits<uint32_t>::max(), "Simulation exhausted");
        const Tick next = tick + 1;
        auto controls = emitters;
        auto serial = lastEvent;
        std::set<uint32_t> cleared;
        std::map<uint32_t, std::vector<Batch>> batches;
        uint32_t remaining = start.candidateBudget;
        const auto schedule = [&](uint32_t source, Emitter& emitter, uint32_t count)
        {
            Require(count <= remaining, "Candidate budget exceeded");
            remaining -= count;
            batches[source].push_back(
                {++emitter.emissions, emitter.configuration, emitter.payload, count});
        };

        // Stage all controls before mutation. Bursts capture their configuration at the
        // event, continuous emission uses the final settings of the step.
        for (const auto& event : events)
        {
            Validate(event);
            Require(event.tick == next && event.serial > serial, "Out-of-order event");
            serial = event.serial;
            auto& emitter = controls[event.emitter];
            if (const auto* p = std::get_if<Payload>(&event.action))
            {
                emitter.payload = *p;
                emitter.configuration = serial;
            }
            else if (const auto* burst = std::get_if<Burst>(&event.action))
            {
                schedule(event.emitter, emitter, burst->count);
            }
            else if (const auto* rate = std::get_if<Rate>(&event.action))
            {
                emitter.rate = rate->perSecond;
                if (!emitter.rate)
                {
                    emitter.remainder = 0;
                }
            }
            else
            {
                cleared.insert(event.emitter);
            }
        }
        for (auto& [source, emitter] : controls)
        {
            const uint64_t total = uint64_t{emitter.remainder} + emitter.rate;
            emitter.remainder = static_cast<uint32_t>(total % start.tickRate);
            if (total >= start.tickRate)
            {
                schedule(source, emitter, static_cast<uint32_t>(total / start.tickRate));
            }
        }

        Changes changes;
        changes.candidates.reserve(start.candidateBudget - remaining);
        for (auto& object : active)
        {
            if (cleared.contains(object.key.emitter))
            {
                changes.deaths.push_back({object.id, DeathReason::Clear, object.current.position});
                continue;
            }
            const auto age = next - object.birth;
            const double seconds = static_cast<double>(age) / start.tickRate;
            auto& pose = object.current;
            pose.position = object.initial.position + seconds * object.velocity;
            pose.position.y -= 0.5 * object.gravity * seconds * seconds;
            pose.orientation = glm::angleAxis(object.angularVelocity * seconds, object.axis) *
                               object.initial.orientation;
            if (ResolveGroundContact(object, static_cast<double>(age), start.tickRate))
            {
                changes.deaths.push_back({object.id, DeathReason::Contact, pose.position});
            }
            else if (object.lifetime && age >= object.lifetime)
            {
                changes.deaths.push_back({object.id, DeathReason::Lifetime, pose.position});
            }
        }

        std::ranges::sort(changes.deaths, {}, &Death::id);
        for (const auto& death : changes.deaths)
        {
            const size_t index = indices.at(death.id);
            if (index != active.size() - 1)
            {
                active[index] = active.back();
                indices.at(active[index].id) = index;
            }
            active.pop_back();
            indices.erase(death.id);
        }
        deaths += changes.deaths.size();

        for (const auto& [source, list] : batches)
        {
            for (const auto& batch : list)
            {
                for (uint32_t i = 0; i < batch.count; ++i)
                {
                    const CandidateKey key{source, batch.emission, i};
                    ObjectId id = 0;
                    if (active.size() < start.capacity)
                    {
                        id = ++births;
                        indices.emplace(id, active.size());
                        active.push_back(
                            Spawn(start.seed, key, id, next, batch.configuration, batch.payload));
                    }
                    else
                    {
                        ++rejected;
                    }
                    changes.candidates.push_back({key, batch.configuration, id});
                }
            }
        }
        emitters = std::move(controls);
        lastEvent = serial;
        tick = next;
        return changes;
    }
}
