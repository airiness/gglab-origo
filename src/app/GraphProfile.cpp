#include <origo/app/GraphProfile.h>

#include <origo/core/Require.h>

#include <algorithm>

namespace origo::app
{
    namespace
    {
        namespace p = profiling;
        namespace rg = rendergraph;
        using State = p::Availability;
        using core::Require;

        p::TimingDetail Detail(rg::TimingMode mode)
        {
            using enum rg::TimingMode;
            switch (mode)
            {
            case Graph:
                return p::TimingDetail::Graph;
            case Selected:
                return p::TimingDetail::Selected;
            case All:
                return p::TimingDetail::All;
            case Off:
                return p::TimingDetail::Off;
            }
            return p::TimingDetail::Off;
        }

        p::GpuFailure Failure(rhi::RhiErrorKind error)
        {
            using enum rhi::RhiErrorKind;
            switch (error)
            {
            case Backend:
                return p::GpuFailure::ReadBackend;
            case InvalidUsage:
                return p::GpuFailure::ReadInvalidUsage;
            case DeviceLost:
                return p::GpuFailure::ReadDeviceLost;
            case ExecutionUnknown:
                return p::GpuFailure::ReadExecutionUnknown;
            case OutOfDescriptors:
                return p::GpuFailure::ReadOutOfDescriptors;
            }
            std::terminate();
        }

        p::GpuFailure Failure(rhi::TimestampError error)
        {
            using enum rhi::TimestampError;
            switch (error)
            {
            case InvalidClock:
                return p::GpuFailure::DecodeInvalidClock;
            case MismatchedRecording:
                return p::GpuFailure::DecodeMismatchedRecording;
            case InvalidRange:
                return p::GpuFailure::DecodeInvalidRange;
            case AmbiguousWrap:
                return p::GpuFailure::DecodeAmbiguousWrap;
            }
            std::terminate();
        }

        void Decode(p::GpuRecord& graph, const rg::GpuTimingResult& result)
        {
            const auto& decision = result.plan.decision;
            if (result.recording.domain != graph.domain ||
                result.recording.generation != graph.generation ||
                result.recording.page != graph.page || result.plan.passes.size() != graph.count ||
                graph.count > graph.passes.size() ||
                result.recording.count != 2 * (graph.count + 1) ||
                Detail(decision.requested) != graph.requested ||
                Detail(decision.actual) != graph.actual ||
                static_cast<uint32_t>(decision.issue) != graph.issue)
            {
                graph.state = State::InvalidIdentity;
                return;
            }
            graph.state = State::ReadFailed;
            graph.upperBoundNs = result.upperBoundNs;
            graph.stage = result.clock.stage == rhi::TimestampStage::AllCommands
                              ? p::TimestampStage::AllCommands
                          : result.clock.stage == rhi::TimestampStage::EndOfPipe
                              ? p::TimestampStage::EndOfPipe
                              : p::TimestampStage::Unknown;
            graph.ticksPerSecond = result.clock.ticksPerSecond;
            graph.nanosecondsPerTick = result.clock.nanosecondsPerTick;
            graph.validBits = result.clock.validBits;
            if (result.error)
            {
                graph.failure = Failure(*result.error);
                return;
            }
            std::array<rhi::TimestampDelta, p::kMaxTimedPasses> bodies;
            const auto total = result.MeasureAll(std::span(bodies).first(graph.count));
            if (const auto* error = std::get_if<rhi::TimestampError>(&total))
            {
                graph.failure = Failure(*error);
                return;
            }
            if (std::ranges::any_of(
                    result.plan.passes, [&](const auto& pass)
                    { return pass.name.size() >= graph.passes.front().name.size(); }))
            {
                graph.failure = p::GpuFailure::DecodeNameTooLong;
                return;
            }
            graph.graph = {result.ticks.front(), result.ticks.back(),
                           std::get<rhi::TimestampDelta>(total).nanoseconds};
            for (size_t i = 0; i < graph.count; ++i)
            {
                const auto& source = result.plan.passes[i];
                auto& pass = graph.passes[i];
                pass.body = {result.ticks[source.body.begin], result.ticks[source.body.end],
                             bodies[i].nanoseconds};
                std::ranges::copy(source.name, pass.name.begin());
                pass.index = source.pass;
                pass.kind = static_cast<uint32_t>(source.kind);
                pass.occurrence = source.occurrence;
                pass.occurrenceCount = source.occurrenceCount;
            }
            graph.state = State::Available;
        }
    }

    void DescribeGraph(p::GpuRecord& graph, const rg::ExecutionObservation& observation,
                       const rg::TimingRequest& request)
    {
        const auto& result = observation.result;
        if (const auto* counts = observation.commands; counts && result.point)
        {
            graph.barriers = {counts->baseBarriers, counts->resolvedBarriers, counts->barriers};
        }
        graph.requested = Detail(request.mode);
        if (!request.targets.empty())
        {
            Require(request.targets.front().name.size() < graph.target.size(),
                    "Timing target too long");
            std::ranges::copy(request.targets.front().name, graph.target.begin());
            graph.targetOccurrence = request.targets.front().occurrence;
        }
        if (!result.point)
        {
            using enum rg::ExecutionStatus;
            graph.attempt = result.status == Cancelled     ? p::Attempt::Cancelled
                            : result.status == Failed      ? p::Attempt::Unknown
                            : result.status == Recorded    ? p::Attempt::Recorded
                            : result.status == NotEnqueued ? p::Attempt::Rejected
                                                           : p::Attempt::Started;
            graph.id.graph = result.key.graph;
            graph.id.submission = result.key.submission;
            if (result.status == Cancelled)
            {
                graph.state = State::Cancelled;
            }
            else if (result.status == NotEnqueued || result.status == Failed)
            {
                graph.state = State::Rejected;
            }
            return;
        }
        // A host run has one device generation and one graphics queue.
        graph.id = {result.key.graph, result.key.submission, result.point, 1, 1};
        const auto& decision = request.decision;
        graph.attempt = p::Attempt::Submitted;
        graph.actual = Detail(decision.actual);
        graph.issue = static_cast<uint32_t>(decision.issue);
        if (request.mode == rg::TimingMode::Off)
        {
            return;
        }
        if (decision.actual == rg::TimingMode::Off)
        {
            graph.state = decision.issue == rg::TimingIssue::Unsupported ? State::Unsupported
                          : decision.issue == rg::TimingIssue::Busy      ? State::BudgetFull
                                                                         : State::Rejected;
            return;
        }
        const auto& token = decision.recording;
        Require(token.count >= 2 && token.count <= kGraphMarkers && token.count % 2 == 0,
                "Missing timestamp reservation");
        graph.state = State::Pending;
        graph.page = token.page;
        graph.generation = token.generation;
        graph.domain = token.domain;
        graph.count = token.count / 2 - 1;
    }

    bool DeliverTiming(p::History& history, p::Handle handle, const rhi::Queue& queue,
                       const rg::GpuTimingResult& result, uint64_t step, uint64_t nowNs)
    {
        const auto* sample = history.Find(handle);
        const auto& key = result.key;
        if (!sample || key.run != handle.key.run || key.operation != handle.key.operation ||
            !result.point || !queue.Owns(*result.point))
        {
            return false;
        }
        const bool output = sample->outputGraph.id.graph == key.graph;
        auto record = output ? sample->outputGraph : sample->sceneGraph;
        if (record.id != p::Submission{key.graph, key.submission, result.point->GetValue(), 1, 1})
        {
            return false;
        }
        record.collected = step;
        record.collectedNs = nowNs;
        Decode(record, result);
        return history.DeliverGpu(handle, output, record);
    }
}
