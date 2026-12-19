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

        bool Decode(p::GpuRecord& graph, const rg::GpuTimingResult& result)
        {
            if (result.recording.domain != graph.domain ||
                result.recording.generation != graph.generation ||
                result.recording.page != graph.page || result.plan.passes.size() != graph.count)
            {
                graph.state = State::InvalidIdentity;
                return false;
            }
            graph.state = State::ReadFailed;
            graph.upperBoundNs = result.upperBoundNs;
            graph.ticksPerSecond = result.clock.ticksPerSecond;
            graph.nanosecondsPerTick = result.clock.nanosecondsPerTick;
            graph.validBits = result.clock.validBits;
            if (result.error)
            {
                graph.issue = static_cast<uint32_t>(*result.error);
                return false;
            }
            const auto interval =
                [&](p::Interval& out, rg::TimingInterval indices, std::optional<rg::PassIndex> pass)
            {
                const auto measured = result.Measure(pass);
                const auto* delta = std::get_if<rhi::TimestampDelta>(&measured);
                if (!delta)
                {
                    return false;
                }
                out = {result.ticks[indices.begin], result.ticks[indices.end], delta->nanoseconds};
                return true;
            };
            if (!interval(graph.graph, result.plan.graph, {}))
            {
                return false;
            }
            for (size_t i = 0; i < graph.count; ++i)
            {
                const auto& source = result.plan.passes[i];
                auto& pass = graph.passes[i];
                if (source.name.size() >= pass.name.size() ||
                    !interval(pass.body, source.body, source.pass))
                {
                    return false;
                }
                std::ranges::copy(source.name, pass.name.begin());
                pass.index = source.pass;
                pass.kind = static_cast<uint32_t>(source.kind);
                pass.occurrence = source.occurrence;
                pass.occurrenceCount = source.occurrenceCount;
            }
            graph.state = State::Available;
            return true;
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
        Require(token.count >= 2 && token.count <= kGraphMarkers, "Missing timestamp reservation");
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
