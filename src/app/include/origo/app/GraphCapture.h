#pragma once

#include <origo/capture/Submission.h>
#include <origo/rendergraph/GpuTimings.h>

namespace origo::app
{
    [[nodiscard]] inline capture::TimingSource TimingSource(rhi::TimestampRecording token) noexcept
    {
        return {token.domain, token.page, token.generation, token.count};
    }

    [[nodiscard]] inline capture::GraphId GraphIdentity(rendergraph::ExecutionKey key,
                                                        uint64_t point) noexcept
    {
        return {key.run, key.operation, key.graph, key.submission, point};
    }

    // Only the host knows which queue owns the actual business receipt.
    [[nodiscard]] inline std::optional<capture::SubmittedGraph>
    CaptureGraph(const rhi::Queue& queue, const rhi::SyncPoint& point,
                 const rendergraph::ExecutionObservation& observation,
                 const rendergraph::TimingRequest* timing) noexcept
    {
        const auto& result = observation.result;
        const auto& key = result.key;
        if (result.status != rendergraph::ExecutionStatus::Submitted || !queue.Owns(point) ||
            result.point != point.GetValue() || !key.run || key.run != observation.ids.Run() ||
            !key.operation || key.operation != observation.operation || !key.graph ||
            !key.submission)
        {
            return {};
        }
        capture::SubmittedGraph graph{GraphIdentity(key, result.point)};
        if (timing && timing->mode != rendergraph::TimingMode::Off)
        {
            const auto& decision = timing->decision;
            if (decision.actual != rendergraph::TimingMode::Off)
            {
                graph.source = TimingSource(decision.recording);
                graph.timing = capture::Delivery::Pending;
            }
            else
            {
                graph.timing = decision.issue == rendergraph::TimingIssue::Busy
                                   ? capture::Delivery::BudgetFull
                                   : capture::Delivery::Failed;
            }
        }
        return graph;
    }

    // The timing owner supplies the already decoded graph duration, or no value on failure.
    [[nodiscard]] inline bool CaptureTiming(capture::Submission& submission,
                                            const rhi::Queue& queue,
                                            const rendergraph::GpuTimingResult& result,
                                            std::optional<double> nanoseconds) noexcept
    {
        return result.point && queue.Owns(*result.point) &&
               submission.DeliverTiming(GraphIdentity(result.key, result.point->GetValue()),
                                        TimingSource(result.recording), nanoseconds);
    }
}
