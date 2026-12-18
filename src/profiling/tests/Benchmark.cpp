#include <origo/profiling/Recorder.h>

#include "AllocationProbe.h"
#include "Definitions.h"
#include <origo/core/Require.h>

#include <chrono>
#include <iomanip>
#include <iostream>
#include <string_view>

namespace
{
    using namespace origo::profiling;
    using namespace origo::profiling::test;
    using origo::core::Require;

    constexpr uint32_t kIterations = 65'536;
    constexpr uint64_t kSum = uint64_t{kIterations} * (kIterations - 1) / 2;

    struct Measurement
    {
        int64_t totalNs;
        uint64_t allocations;
    };

    template <typename Step> Measurement Measure(Step step)
    {
        using namespace std::chrono;
        // Every case pays the same visible store, including the empty-loop control.
        volatile uint32_t marker = 0;
        StartProbe();
        const auto start = steady_clock::now();
        for (uint32_t i = 0; i < kIterations; ++i)
        {
            marker = i;
            step(i);
        }
        const auto stop = steady_clock::now();
        const auto allocations = StopProbe();
        Require(marker == kIterations - 1 && allocations == 0, "iteration or allocation check");
        return {duration_cast<nanoseconds>(stop - start).count(), allocations};
    }

    void Run(uint32_t round, Recorder& recorder, Recorder& full, ScopeId work,
             CounterId<uint64_t> bytes, Clock clock)
    {
        const auto empty = Measure([](uint32_t) {});
        const auto report = [&](std::string_view name, Measurement result, size_t bytesPerUnit,
                                uint64_t lost, uint64_t reads, uint64_t checksum)
        {
            if (round)
            {
                std::cout << round << ',' << name << ',' << kIterations << ',' << result.totalNs
                          << ',' << static_cast<double>(result.totalNs) / kIterations << ','
                          << static_cast<double>(result.totalNs - empty.totalNs) / kIterations
                          << ',' << bytesPerUnit << ',' << lost << ',' << reads << ','
                          << result.allocations << ',' << checksum << '\n';
            }
        };
        report("empty", empty, 0, 0, 0, 0);

        const auto disabled = recorder.Begin(1, {});
        uint64_t evaluated = 0;
        const auto off = Measure(
            [&](uint32_t)
            {
                ORIGO_PROFILE_SCOPE(disabled, work);
                ORIGO_PROFILE_COUNTER(disabled, bytes, ++evaluated);
            });
        Require(!evaluated && !recorder.Finish(), "disabled producer evaluated a value");
        report("off", off, 0, 0, 0, evaluated);

        uint64_t ticks = 0;
        const auto pair = Measure(
            [&](uint32_t)
            {
                const auto start = clock.read(clock.state);
                const auto end = clock.read(clock.state);
                ticks += end - start;
            });
        Require(ticks <= static_cast<uint64_t>(pair.totalNs), "clock pair escaped batch");
        report("clock-pair", pair, 0, 0, 2 * kIterations, ticks);

        const auto scopes = recorder.Begin(2, {.scopes = true});
        const auto single = Measure([&](uint32_t) { ORIGO_PROFILE_SCOPE(scopes, work); });
        const auto block = recorder.Finish().value();
        Require(block.scopes.size() == kIterations && !block.diagnostics.droppedScopes &&
                    block.diagnostics.clockReads == 2 * kIterations,
                "single scope coverage");
        uint64_t elapsed = 0;
        for (const auto& scope : block.scopes)
        {
            Require(scope.parent == kNoScope && scope.definition == work.Index(), "scope ID");
            elapsed += scope.SelfTicks().value();
        }
        report("scope", single, sizeof(ScopeRecord), 0, block.diagnostics.clockReads, elapsed);

        const auto nested = recorder.Begin(3, {.scopes = true});
        const auto tree = Measure(
            [&](uint32_t)
            {
                ORIGO_PROFILE_SCOPE(nested, work);
                ORIGO_PROFILE_SCOPE(nested, work);
            });
        const auto nodes = recorder.Finish().value();
        Require(nodes.scopes.size() == 2 * kIterations && !nodes.diagnostics.droppedScopes &&
                    nodes.diagnostics.clockReads == 4 * kIterations,
                "nested coverage");
        uint64_t self = 0;
        for (uint32_t i = 0; i < kIterations * 2; i += 2)
        {
            const auto& parent = nodes.scopes[i];
            const auto& child = nodes.scopes[i + 1];
            Require(parent.parent == kNoScope && child.parent == i &&
                        parent.SelfTicks().value() + child.SelfTicks().value() ==
                            parent.ElapsedTicks(),
                    "bad nesting");
            self += parent.SelfTicks().value();
        }
        report("nested-pair", tree, 2 * sizeof(ScopeRecord), 0, nodes.diagnostics.clockReads, self);

        const auto counters = recorder.Begin(4, {.counters = true});
        const auto counter =
            Measure([&](uint32_t i) { ORIGO_PROFILE_COUNTER(counters, bytes, uint64_t{i}); });
        const auto samples = recorder.Finish().value();
        Require(samples.counters.size() == kIterations && !samples.diagnostics.droppedCounters &&
                    !samples.diagnostics.clockReads,
                "counter coverage");
        uint64_t sum = 0;
        for (const auto& sample : samples.counters)
        {
            Require(sample.definition == bytes.Index(), "counter ID");
            sum += std::get<uint64_t>(sample.value);
        }
        Require(sum == kSum, "counter total");
        report("counter", counter, sizeof(CounterRecord), 0, 0, sum);

        uint64_t operations = 0;
        const auto handoff = Measure(
            [&](uint32_t i)
            {
                static_cast<void>(recorder.Begin(i, {.counters = true}));
                operations += recorder.Finish().value().operation;
            });
        Require(operations == kSum, "handoff operation total");
        report("handoff", handoff, 0, 0, 0, operations);

        const auto saturated = full.Begin(5, {.counters = true});
        const auto drop =
            Measure([&](uint32_t i) { ORIGO_PROFILE_COUNTER(saturated, bytes, uint64_t{i}); });
        const auto skipped = full.Finish().value();
        const auto lost = skipped.diagnostics.droppedCounters;
        Require(lost == kIterations && !skipped.diagnostics.clockReads && skipped.counters.empty(),
                "saturation diagnostics");
        report("saturated", drop, 0, lost, 0, lost);
    }
}

int main()
{
    try
    {
        Dictionary dictionary(2);
        const auto work = dictionary.Register<kWork>();
        const auto bytes = dictionary.Register<kBytes>();
        const auto clock = Clock::Steady();
        Recorder recorder(dictionary, 2 * kIterations, kIterations, clock);
        Recorder full(dictionary, 0, 0, clock);
        std::cout << std::fixed << std::setprecision(3)
                  << "round,case,iterations,totalNs,nsPerUnit,netNsPerUnit,recordBytesPerUnit,"
                     "dropped,clockReads,allocations,checksum\n";
        // Warm all paths once. Report every subsequent batch without performance thresholds.
        for (uint32_t i = 0; i <= 7; ++i)
        {
            Run(i, recorder, full, work, bytes, clock);
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
