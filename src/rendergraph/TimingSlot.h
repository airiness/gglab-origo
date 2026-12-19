#pragma once

#include <origo/rendergraph/GpuTimings.h>

#include <chrono>

namespace origo::rendergraph::detail
{
    struct TimingSlot
    {
        GpuTimings& pool;
        rhi::TimestampPage page;
        std::unique_ptr<GpuTimingResult> result;
        std::chrono::steady_clock::time_point started;

        std::optional<rhi::RhiError> Begin(rhi::CommandList& list);
        void Submit(rhi::SyncPoint point, ExecutionKey key) noexcept;
        void Cancel(std::optional<rhi::RhiErrorKind> fault = {}) noexcept;
    };
}
