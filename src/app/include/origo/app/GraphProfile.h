#pragma once

#include <origo/profiling/History.h>
#include <origo/rendergraph/GpuTimings.h>

#include <optional>

namespace origo::app
{
    inline constexpr size_t kProfileBudgetBytes = 64 * 1024 * 1024;

    // Only the graph scopes repeat within an operation. The dictionary needs each
    // definition once, while the recorder needs space for every occurrence.
    struct RecordingBudget
    {
        uint32_t definitions, scopes, counters;
    };

    [[nodiscard]] consteval RecordingBudget
    ProfileRecordingBudget(size_t singleScopes, size_t graphScopes, size_t counters)
    {
        using Sample = profiling::Sample;
        if (singleScopes > profiling::kMaxScopes ||
            graphScopes > (profiling::kMaxScopes - singleScopes) / Sample::kGraphs ||
            counters > profiling::kMaxCounters)
        {
            throw "Recording exceeds the fixed profiling sample";
        }
        return {static_cast<uint32_t>(singleScopes + graphScopes + counters),
                static_cast<uint32_t>(singleScopes + Sample::kGraphs * graphScopes),
                static_cast<uint32_t>(counters)};
    }

    [[nodiscard]] profiling::HistoryBudget ProfileHistoryBudget(size_t groups, size_t pending,
                                                                size_t members, size_t bytes);

    // A page covers the entire graph and all the pass bodies that fit in a sample.
    inline constexpr uint32_t kGraphMarkers =
        rendergraph::kMarkersPerInterval * (1 + profiling::kMaxTimedPasses);
    [[nodiscard]] constexpr rendergraph::TimingBudget GraphTimingBudget(uint32_t pages)
    {
        constexpr uint64_t kPageBytes = kGraphMarkers * sizeof(uint64_t);
        return {pages, kGraphMarkers, pages * kPageBytes, pages};
    }

    // Host runs use a single device generation and one graphics queue.
    [[nodiscard]] rendergraph::TimingMode GraphTimingMode(profiling::TimingDetail detail);
    void DescribeGraph(profiling::GpuRecord& graph,
                       const rendergraph::ExecutionObservation& observation,
                       const rendergraph::TimingRequest& request);

    // The caller resolves the operation. Verify its graph, queue and page generation
    // against the original admission before publishing a delayed result. On acceptance,
    // optionally return the decoded duration even if delivery retires the sample.
    [[nodiscard]] bool DeliverTiming(profiling::History& history, profiling::Handle handle,
                                     const rhi::Queue& queue,
                                     const rendergraph::GpuTimingResult& result, uint64_t step,
                                     uint64_t nowNs, std::optional<double>* graphNs = nullptr);
}
