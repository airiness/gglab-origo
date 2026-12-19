#pragma once

#include <origo/profiling/History.h>
#include <origo/rendergraph/GpuTimings.h>

namespace origo::app
{
    // Host runs use a single device generation and one graphics queue.
    inline constexpr uint32_t kGraphMarkers = 2 * (1 + profiling::kMaxTimedPasses);
    void DescribeGraph(profiling::GpuRecord& graph,
                       const rendergraph::ExecutionObservation& observation,
                       const rendergraph::TimingRequest& request);

    // The caller resolves the operation. Verify its graph, queue and page generation
    // against the original admission before publishing a delayed result.
    [[nodiscard]] bool DeliverTiming(profiling::History& history, profiling::Handle handle,
                                     const rhi::Queue& queue,
                                     const rendergraph::GpuTimingResult& result, uint64_t step,
                                     uint64_t nowNs);
}
