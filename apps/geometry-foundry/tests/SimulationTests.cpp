#include "Reference.h"

#include <origo/core/Require.h>

#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

namespace
{
    using namespace origo::foundry;
    using origo::core::Require;

    Recording ReadRecipe(const char* path)
    {
        std::ifstream input(path, std::ios::binary);
        return Load(input);
    }

    template <typename F> void ExpectError(F operation, std::string_view message)
    {
        try
        {
            operation();
        }
        catch (const std::runtime_error& error)
        {
            Require(std::string_view(error.what()).find(message) != std::string_view::npos,
                    error.what());
            return;
        }
        throw std::runtime_error("Accepted invalid input or evidence");
    }

    void CheckOneTick()
    {
        const auto input = ReadRecipe("one-tick-lifetime.txt");
        test::CheckAgainstReference(input);
        for (const unsigned phase : {0u, 1u})
        {
            unsigned samples = 0;
            unsigned withObject = 0;
            Replay replay(input);
            const auto& world = replay.GetWorld();
            while (auto changes = replay.Advance())
            {
                Require((world.Find(1) != nullptr) == (world.tick == 121), "Q interval");
                if (world.tick == 121)
                {
                    Require(world.Find(1)->current.position.y == 0.26 &&
                                changes->candidates.size() == 1,
                            "Q must start at age zero");
                }
                if (world.tick == 122)
                {
                    const auto& death = changes->deaths.at(0);
                    Require(death.id == 1 && death.reason == DeathReason::Contact &&
                                std::abs(death.position.y - 0.247159375) < 1e-14,
                            "Q contact");
                }
                if (world.tick >= 119 && world.tick % 2 == phase)
                {
                    ++samples;
                    withObject += world.Find(1) != nullptr;
                }
            }
            Require(world.tick == 124 && samples == 3 && withObject == phase && world.births == 1 &&
                        world.deaths == 1,
                    "Sampling phase or lifecycle");
        }
        test::CheckAgainstReference(ReadRecipe("last-slot.txt"));
    }

    std::string RunAt(const Recording& input, uint32_t hostHz)
    {
        Replay replay(input);
        std::ostringstream trace;
        uint32_t demand = 0;
        unsigned frame = 0;
        while (!replay.IsComplete())
        {
            // Model a six-frame stall and catch up all requested steps without skipping ticks.
            ++frame;
            demand += input.GetStart().tickRate * (frame == 4 ? 7u : 1u);
            while (demand >= hostHz && !replay.IsComplete())
            {
                demand -= hostHz;
                const auto changes = replay.Advance();
                Require(changes.has_value(), "Unexpected pause");
                WriteCheckpoint(trace, replay.GetWorld(), *changes);
            }
        }
        return trace.str();
    }

    void CheckRateAndReplay()
    {
        const auto rain = ReadRecipe("rain.txt");
        test::CheckAgainstReference(rain);
        Replay replay(rain);
        const auto& world = replay.GetWorld();
        replay.SetPaused(true);
        Require(!replay.Advance() && !world.tick && world.emitters.empty(), "Paused events");
        const auto first = replay.Step();
        Require(first.candidates.size() == 16 && world.tick == 1, "First tick");
        Require(!replay.Advance() && world.tick == 1 && world.emitters.at(1).remainder == 40,
                "Single step must preserve pause and fractional credit");
        replay.SetPaused(false);
        Require(replay.Step().candidates.size() == 17 && replay.Step().candidates.size() == 17,
                "Second and third ticks");
        while (world.tick < 60)
        {
            replay.Step();
        }
        Require(world.births + world.rejected == 1000 && world.rejected > 0 &&
                    world.emitters.at(1).remainder == 0,
                "One second must consume 1000 candidates");

        std::stringstream tape;
        Save(tape, rain);
        auto loaded = Load(tape);
        const auto expected = RunAt(rain, 30);
        auto actual = RunAt(loaded, 144);
        std::istringstream left(expected);
        std::istringstream right(actual);
        Compare(left, right);

        // Change only a recorded outcome. A later independent error must not mask the first.
        const auto firstError = actual.find("tick 2 candidate 1/2/0 config 1 birth 17");
        Require(firstError != std::string::npos, "Missing candidate checkpoint");
        actual.at(actual.find("17", firstError)) = '9';
        actual.append("extra\n");
        std::istringstream original(expected);
        std::istringstream corrupt(actual);
        ExpectError([&] { Compare(original, corrupt); },
                    "tick 2 candidate 1/2/0 config 1 birth 97");
        Require(RunAt(loaded, 60) == expected, "Outcomes must never feed the simulation");
    }

    void CheckLiveRecording()
    {
        LiveRecording live({60, 3, 17, 4});
        const auto& world = live.GetWorld();
        std::ostringstream observed;
        const auto checkpoint = [&](Changes changes)
        {
            WriteCheckpoint(observed, world, changes);
            return changes;
        };
        ExpectError([&] { live.Stop(); }, "final tick");
        ExpectError([&] { live.Commit({7, Burst{0}}); }, "Empty burst");
        Payload payload;
        payload.gravity = 0;
        payload.lifetime = 2;
        Require(live.Commit({7, payload}) == 1 && live.Commit({7, Rate{90}}) == 2,
                "First configuration and rate");
        const auto first = checkpoint(live.Advance().value());
        Require(first.candidates.size() == 1 && first.candidates[0].key == CandidateKey{7, 1, 0} &&
                    first.candidates[0].accepted == 1 && world.emitters.at(7).remainder == 30,
                "First continuous birth");

        live.SetPaused(true);
        payload.shape = Shape::Sphere;
        payload.lifetime = 1;
        live.Commit({7, payload});
        live.Commit({7, Burst{1}});
        payload.shape = Shape::Torus;
        payload.lifetime = 4;
        live.Commit({7, payload});
        live.Commit({7, Burst{1}});
        Require(!live.Advance() && world.tick == 1 && world.lastEvent == 2 &&
                    world.emitters.at(7).remainder == 30,
                "Paused commands leaked into the completed prefix");
        ExpectError([&] { live.Stop(); }, "Unprocessed events");
        const auto second = checkpoint(live.Step());
        Require(!live.Advance() && world.tick == 2 && world.lastEvent == 6 && world.Find(1) &&
                    world.Find(2) && world.Find(3) && world.Find(1)->shape == Shape::Cube &&
                    world.Find(2)->shape == Shape::Sphere && world.Find(3)->shape == Shape::Torus,
                "Single step or burst snapshots");
        const Candidate expected[] = {
            {{7, 2, 0}, 3, 2}, {{7, 3, 0}, 5, 3}, {{7, 4, 0}, 5, 0}, {{7, 4, 1}, 5, 0}};
        Require(second.candidates.size() == std::size(expected), "Burst and continuous demand");
        for (size_t i = 0; i < std::size(expected); ++i)
        {
            const auto& actual = second.candidates[i];
            Require(actual.key == expected[i].key &&
                        actual.configuration == expected[i].configuration &&
                        actual.accepted == expected[i].accepted,
                    "Burst configuration or capacity refusal");
        }
        live.SetPaused(false);
        const auto third = checkpoint(live.Advance().value());
        Require(third.deaths.size() == 2 && third.deaths[0].id == 1 && third.deaths[1].id == 2 &&
                    third.deaths[0].reason == DeathReason::Lifetime &&
                    third.deaths[1].reason == DeathReason::Lifetime &&
                    third.candidates.at(0).key == CandidateKey{7, 5, 0} &&
                    third.candidates.at(0).accepted == 4,
                "Expiry and admission after capacity refusals");
        live.Commit({7, Rate{0}});
        Require(checkpoint(live.Step()).candidates.empty() && world.emitters.at(7).remainder == 0,
                "Stop must discard fractional credit");
        live.Commit({7, Clear{}});
        live.Commit({7, Burst{1}});
        const auto fifth = checkpoint(live.Step());
        Require(fifth.deaths.size() == 2 && fifth.deaths[0].id == 3 && fifth.deaths[1].id == 4 &&
                    fifth.deaths[0].reason == DeathReason::Clear &&
                    fifth.candidates.at(0).accepted == 5 && world.births == 5,
                "Clear must retain the emitter and object history");
        while (world.tick < 10)
        {
            checkpoint(live.Advance().value());
        }
        const auto recording = live.Stop();
        Require(recording.GetEnd() == 10 && recording.GetEvents().size() == 9 &&
                    world.active.empty() && world.deaths == 5 && world.rejected == 2 &&
                    !live.Advance(),
                "Stopped prefix lost its quiet tail");
        ExpectError([&] { live.Commit({7, Clear{}}); }, "stopped");
        ExpectError([&] { live.Step(); }, "stopped");
        ExpectError([&] { live.Stop(); }, "stopped");

        std::stringstream tape;
        Save(tape, recording);
        const auto loaded = Load(tape);
        test::CheckAgainstReference(loaded);
        for (const auto hz : {30u, 144u})
        {
            std::istringstream reference(observed.str());
            std::istringstream replay(RunAt(loaded, hz));
            Compare(reference, replay);
        }

        // Both edits still describe legal runs. Compare outcomes to the original live prefix.
        Recording missing(loaded.GetStart(), loaded.GetEnd());
        Recording reordered(loaded.GetStart(), loaded.GetEnd());
        const auto events = loaded.GetEvents();
        for (auto event : events)
        {
            if (event.serial != 2)
            {
                missing.Record(event);
            }
            if (event.serial == 3)
            {
                event.action = events[3].action;
            }
            else if (event.serial == 4)
            {
                event.action = events[2].action;
            }
            reordered.Record(event);
        }
        const auto compare = [&](const Recording& variant)
        {
            std::istringstream reference(observed.str());
            std::istringstream actual(RunAt(variant, 60));
            Compare(reference, actual);
        };
        ExpectError([&] { compare(missing); }, "actual    tick 1 event 1");
        ExpectError([&] { compare(reordered); },
                    "actual    tick 2 candidate 7/2/0 config 1 birth 2");
        compare(loaded);
    }

    void CheckReuse()
    {
        Recording input({60, 3, 42, 8}, 4);
        Payload shortLived;
        shortLived.lifetime = 1;
        input.Record({1, 1, 9, Burst{2}});
        input.Record({1, 2, 2, shortLived});
        input.Record({1, 3, 2, Burst{1}});
        input.Record({1, 4, 2, Payload{}});
        input.Record({1, 5, 2, Burst{1}});
        input.Record({2, 6, 9, Burst{2}});
        input.Record({3, 7, 9, Clear{}});
        input.Record({3, 8, 9, Burst{1}});
        input.Record({4, 9, 2, Clear{}});
        test::CheckAgainstReference(input);
        Replay replay(input);
        const auto& world = replay.GetWorld();
        const auto a = replay.Step();
        Require(a.candidates.at(3).accepted == 0 && world.Find(3) &&
                    world.Find(3)->key == CandidateKey{9, 1, 0},
                "Stable emitter priority");
        const auto b = replay.Step();
        Require(b.deaths.at(0).reason == DeathReason::Lifetime && !world.Find(1) &&
                    world.Find(3) == &world.active.at(0) && world.Find(4) == &world.active.at(2) &&
                    b.candidates.at(0).accepted == 4 && b.candidates.at(1).accepted == 0,
                "Last element must fill the hole before the next birth");
        const auto c = replay.Step();
        Require(c.deaths.size() == 2 && c.deaths[0].id == 3 && c.deaths[1].id == 4 &&
                    world.Find(5) && world.Find(5)->key == CandidateKey{9, 3, 0} && world.Find(2),
                "Clear must preserve history and new input");
        replay.Step();
        Require(world.Find(5) == &world.active.at(0) && !replay.Advance(), "Repeated relocation");
    }

    void CheckContactAndStop()
    {
        Recording input({2, 8, 0, 8}, 5);
        Payload p;
        p.origin.y = 0;
        p.velocity.y = 1;
        p.gravity = 2;
        p.lifetime = 2;
        input.Record({1, 1, 0, p});
        input.Record({1, 2, 0, Burst{1}});
        input.Record({1, 3, 1, Rate{1}});
        input.Record({2, 4, 1, Rate{0}});
        input.Record({3, 5, 1, Rate{1}});
        input.Record({4, 6, 1, Clear{}});
        test::CheckAgainstReference(input);
        Replay replay(input);
        replay.Step();
        Require(replay.Step().deaths.empty(), "Stationary apex below or at radius must survive");
        const auto third = replay.Step();
        Require(third.deaths.at(0).reason == DeathReason::Contact && third.candidates.empty(),
                "Contact takes priority over age, stop discards fractional credit");
        Require(replay.Step().candidates.size() == 1, "Clear does not stop later births");
    }

    void CheckContactBoundaries()
    {
        // A second burst on the decision tick exposes even a one-step timing error.
        const auto check = [](uint32_t hz, double y, double vy, double gravity, Tick decision,
                              bool contact, bool exactHeight = false)
        {
            Recording input({hz, 1, 0, 1}, decision + 1);
            Payload p;
            p.origin.y = y;
            p.velocity.y = vy;
            p.gravity = gravity;
            input.Record({1, 1, 0, p});
            input.Record({1, 2, 0, Burst{1}});
            input.Record({decision, 3, 0, Burst{1}});
            Replay replay(input);
            const auto& world = replay.GetWorld();
            while (world.tick + 1 < decision)
            {
                Require(replay.Step().deaths.empty() && world.Find(1), "Early contact");
            }
            const auto changes = replay.Step();
            Require(changes.candidates.size() == 1 &&
                        changes.candidates.front().accepted == (contact ? 2u : 0u) &&
                        world.Find(contact ? 2 : 1) && !world.Find(contact ? 1 : 2),
                    "Wrong ID or admission at contact boundary");
            Require(contact || changes.deaths.empty(), "Unexpected contact at decision tick");
            const auto deaths = contact ? changes.deaths : replay.Step().deaths;
            Require(deaths.size() == 1 && deaths.front().id == 1 &&
                        deaths.front().reason == DeathReason::Contact,
                    "Missing contact death");
            Require(!exactHeight || deaths.front().position.y == p.radius,
                    "Exact contact height lost in checkpoint");
            test::CheckAgainstReference(input);
        };

        // At ages 5/60 and 21/60 the centre is exactly 1/4 m and moving down.
        // At 7/50 the centre is below the radius but vertical velocity is exactly zero.
        constexpr double kInfinity = std::numeric_limits<double>::infinity();
        for (const double direction : {-kInfinity, 0.0, kInfinity})
        {
            const auto adjacent = [direction](double value)
            { return direction == 0 ? value : std::nextafter(value, direction); };
            check(60, adjacent(0.4375), -2, 6, 6, direction <= 0, direction == 0);
            // Both neighbours of g=6 produce a rounded gap of zero at tick 6.
            check(60, 0.4375, -2, adjacent(6), 6, direction >= 0, direction == 0);
            check(60, adjacent(2), 2.875, 45, 22, direction <= 0, direction == 0);
            check(50, 0, adjacent(3.5), 25, 8, direction < 0);
        }
        // The nearest double to 1/3 is smaller, even though multiplying it by 3 rounds to 1.
        check(3, 0, 1.0 / 3.0, 1, 2, true);
        // Exercise the full-width squared frequency in the independent model.
        constexpr auto kMaxRate = std::numeric_limits<uint32_t>::max();
        check(kMaxRate, 1.25, -static_cast<double>(kMaxRate), 0, 2, true, true);
    }

    void CheckChannels()
    {
        const auto run = [](bool random, uint32_t capacity)
        {
            Recording input({60, capacity, 1234, 4}, 2);
            Payload p;
            p.randomMaterial = random;
            p.shape = Shape::Mixed;
            p.size = 0.7;
            p.spread = 2;
            p.speedSpread = 3;
            p.spin = 4;
            input.Record({1, 1, 7, p});
            input.Record({1, 2, 7, Burst{4}});
            input.Record({2, 3, 7, Clear{}});
            input.Record({2, 4, 7, Burst{2}});
            test::CheckAgainstReference(input);
            Replay replay(input);
            replay.Step();
            replay.Step();
            return replay.GetWorld().active;
        };
        const auto small = run(true, 2);
        const auto large = run(true, 4);
        const auto fixed = run(false, 2);
        bool changed = false;
        for (size_t i = 0; i < small.size(); ++i)
        {
            const auto& a = small[i];
            const auto& b = large.at(i);
            const auto& c = fixed.at(i);
            changed |= a.material != c.material;
            Require(a.id != b.id && a.material == b.material && a.id == c.id && !c.material,
                    "Unexpected capacity or material outcome");
            for (const auto* other : {&b, &c})
            {
                Require(a.key == other->key && a.shape == other->shape &&
                            a.velocity == other->velocity &&
                            a.initial.position == other->initial.position &&
                            a.initial.orientation == other->initial.orientation &&
                            a.angularVelocity == other->angularVelocity,
                        "Material or rejection shifted another random channel");
            }
        }
        Require(changed, "Material control did not exercise a different value");
    }

    void CheckInvalid()
    {
        const auto reject = [](const char* text, const char* reason)
        {
            std::istringstream stream(text);
            ExpectError([&] { Load(stream); }, reason);
        };
        reject("foundry-cpu-9", "version");
        reject("foundry-cpu-1 0 1 0 1 1 0", "tick rate");
        reject("foundry-cpu-1 60 1 0 1 1 1", "Incomplete");
        reject("foundry-cpu-1 60 1 0 1 1 0 birth 1", "Trailing");
        reject("foundry-cpu-1 60 1 0 1 1 1 1 1 1 burst -1", "numeric");
        reject("foundry-cpu-1 60 1 0 1 1 1 1 1 1 birth 1", "Unknown event");
        reject("foundry-cpu-1 60 1 0 1 2 2 1 1 1 clear 2 1 1 clear", "order");
        reject("foundry-cpu-1 60 1 0 1 2 2 2 1 1 clear 1 2 1 clear", "order");
        reject("foundry-cpu-1 60 1 0 1 4294967296 0", "final tick");
        constexpr auto kMax = std::numeric_limits<uint32_t>::max();
        Recording highRate({kMax, 0, 0, 1}, 2);
        highRate.Record({1, 1, 0, Rate{kMax - 1}});
        test::CheckAgainstReference(highRate);
        Replay high(highRate);
        Require(high.Step().candidates.empty() && high.Step().candidates.at(0).accepted == 0,
                "Remainder addition must not wrap");
        World exhausted({60, 0, 0, 1});
        exhausted.tick = kMax;
        ExpectError([&] { exhausted.Step({}); }, "exhausted");
        Recording input({60, 1, 1, 1}, 1);
        Payload invalid;
        invalid.gravity = std::numeric_limits<double>::infinity();
        ExpectError([&] { input.Record({1, 1, 1, invalid}); }, "Nonfinite");
        input.Record({1, 1, 1, Rate{60}});
        input.Record({1, 2, 1, Burst{1}});
        Replay replay(input);
        ExpectError([&] { replay.Step(); }, "budget");
        Require(!replay.GetWorld().tick && replay.GetWorld().emitters.empty(), "Partial mutation");
        LiveRecording live(input.GetStart());
        live.Commit({1, Rate{60}});
        live.Commit({1, Burst{1}});
        ExpectError([&] { live.Step(); }, "budget");
        ExpectError([&] { live.Stop(); }, "Unprocessed events");
        Require(live.GetWorld().tick == 0 && live.Commit({1, Rate{0}}) == 3 &&
                    live.Step().candidates.at(0).accepted == 1,
                "Failed step must keep all pending requests on the same open tick");
        test::CheckAgainstReference(live.Stop());
        std::istringstream left("tick 1\ntick 2\n");
        std::istringstream right("tick 1\n");
        ExpectError([&] { Compare(left, right); }, "line 2");
        std::istringstream reference("tick 1\r\n");
        std::istringstream actual("tick 1\n\r");
        ExpectError([&] { Compare(reference, actual); }, "line 2");
    }

    void CheckTurnover()
    {
        constexpr Tick kTicks = 600;
        for (const uint64_t seed : {0ull, 37ull, 0xffffffffffffffffull})
        {
            Recording input({60, 47, seed, 100}, kTicks);
            uint64_t serial = 0;
            for (uint32_t source = 1; source <= 3; ++source)
            {
                Payload p;
                p.shape = Shape::Mixed;
                p.lifetime = 2 * source;
                p.randomMaterial = true;
                p.origin.y = 0.3;
                p.spread = 0.25;
                p.speedSpread = 4;
                p.spin = 3;
                input.Record({1, ++serial, source, p});
                input.Record({1, ++serial, source, Rate{121 * source}});
            }
            constexpr Tick kPulsePeriod = 13;
            for (Tick t = kPulsePeriod; t <= kTicks; t += kPulsePeriod)
            {
                input.Record({t, ++serial, 3, Burst{18}});
                input.Record({t, ++serial, 2, Clear{}});
                input.Record({t, ++serial, 1, Rate{t % 2 ? 0u : 179u}});
            }
            test::CheckAgainstReference(input);
        }
    }
}

int main(int argc, char** argv)
{
    try
    {
        if (argc == 2 && std::string_view(argv[1]) == "--turnover")
        {
            CheckTurnover();
            return 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "--compare")
        {
            CompareFiles(argv[2], argv[3]);
            return 0;
        }
        Require(argc == 1, "Expected no arguments, --turnover or --compare reference actual");
        const auto crossing = ReadRecipe("constant-work.txt");
        test::CheckAgainstReference(crossing);
        Replay replay(crossing);
        while (!replay.IsComplete())
        {
            replay.Step();
            const auto& world = replay.GetWorld();
            const auto* b = world.Find(2);
            Require(world.Find(1) && (b != nullptr) == (world.tick < 35) &&
                        (world.Find(3) != nullptr) == (world.tick == 36),
                    "Wrong membership");
            if (b)
                Require(b->current.orientation.w == 1.0 && b->current.orientation.y == 0.0,
                        "Aligned cube rotated");
            if (world.tick == 25)
                Require(glm::length(b->current.position - glm::dvec3(5.8, 1.2152, -4)) < 1e-9,
                        "Wrong crossing point");
        }
        CheckOneTick();
        CheckRateAndReplay();
        CheckLiveRecording();
        CheckReuse();
        CheckContactAndStop();
        CheckContactBoundaries();
        CheckChannels();
        CheckInvalid();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
