#include "ViewerProfile.h"
#include "ViewerDiagnostics.h"

#include <origo/core/Require.h>
#include <origo/math/Math.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <chrono>

namespace origo::viewer
{
    namespace
    {
        namespace p = profiling;
        namespace rg = rendergraph;
        using State = p::Availability;
        using core::Require;
        constexpr uint32_t kMarkers = 2 * (1 + p::kMaxTimedPasses);
        constexpr size_t kTimingPages = 2 * kFrameSlots;
        constexpr size_t kChangeCapacity = 256;
        constexpr size_t kRecordsPerGroup =
            1 + p::kMaxScopes + p::kMaxCounters + 2 * p::kMaxTimedPasses + 3;

        size_t RetentionPins(size_t members)
        {
            Require(members < SIZE_MAX, "Invalid profile retention capacity");
            return members + 1; // One independent Hold may outlive a complete measurement.
        }

        uint64_t CollectionTime()
        {
            using namespace std::chrono;
            return static_cast<uint64_t>(
                duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
        }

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
            // A Viewer run has one device generation and one graphics queue.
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
            Require(token.count >= 2 && token.count <= kMarkers, "Missing timestamp reservation");
            graph.state = State::Pending;
            graph.page = token.page;
            graph.generation = token.generation;
            graph.domain = token.domain;
            graph.count = token.count / 2 - 1;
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

        p::WorkRecord Project(const render::GeometryWorkResult& result, uint64_t step)
        {
            const auto* stats = std::get_if<render::GeometryWorkStatistics>(&result.value);
            const auto* details = GetWorkDetails(result);
            const bool failure = std::holds_alternative<render::GeometryWorkFailure>(result.value);
            if (details)
            {
                stats = &details->statistics;
            }
            if (!stats)
            {
                return {State::ReadFailed, step};
            }
            if (stats->observedSequence != result.publication.sequence)
            {
                return {State::InvalidIdentity, step};
            }
            return {failure ? State::FailedValidation : State::Available,
                    step,
                    stats->testedInstances,
                    stats->passedInstances,
                    stats->requestedCount,
                    stats->effectiveCount,
                    stats->droppedCount,
                    stats->invalidWorkItems,
                    failure && details,
                    stats->invalidInputs,
                    stats->numericFallbacks,
                    stats->overflow};
        }
    }

    ViewerProfile::ViewerProfile(rhi::Device& device, render::RenderScene& scene,
                                 render::SceneSession& session, std::string_view mode,
                                 size_t members, size_t budgetBytes, uint32_t historyGroups)
        : m_Queue(device.GetGraphicsQueue()), m_Scene(scene),
          m_History(m_Writer.Run(), 1,
                    {historyGroups, kOutstanding, RetentionPins(members), kChangeCapacity,
                     budgetBytes / 2, budgetBytes / 2, historyGroups * kRecordsPerGroup},
                    m_Writer.Definitions()),
          m_Timings(device, {kTimingPages, kMarkers, kTimingPages * kMarkers * sizeof(uint64_t),
                             kTimingPages}),
          m_SceneTiming{m_Timings, rg::TimingMode::Off, {}, rg::TimingFallback::Skip},
          m_OutputTiming{m_Timings, rg::TimingMode::Off, {}, rg::TimingFallback::Skip},
          m_Buffer(session.CreatePollBuffer())
    {
        Select(mode);
    }

    ViewerProfile::~ViewerProfile()
    {
        // A host exception can interrupt the operation before its receipt is published.
        if (m_Active)
        {
            m_Root.reset();
            if (m_Recording.cpu.scopes || m_Recording.cpu.counters)
            {
                static_cast<void>(m_Writer.EndBlock(m_Scene, nullptr, nullptr));
            }
        }
        m_Timings.Stop();
    }

    void ViewerProfile::Select(std::string_view mode)
    {
        Require(!m_Active && (mode == "cpu" || mode == "graph" || mode == "all" || mode == "off"),
                "Expected a complete operation boundary and a known profiling mode");
        Configure({{mode != "off", mode != "off"},
                   mode == "all"     ? rg::TimingMode::All
                   : mode == "graph" ? rg::TimingMode::Graph
                                     : rg::TimingMode::Off});
    }

    void ViewerProfile::Configure(const ViewerRecording& recording)
    {
        Require(!m_Active, "Recording changes require an operation boundary");
        m_Recording = recording;
        m_Writer.SelectCpu(recording.cpu);
        const auto configure =
            [&](rg::TimingRequest& request, rg::TimingTarget& target, const auto& name)
        {
            request.decision = {};
            request.mode = recording.gpu;
            request.targets = {};
            if (request.mode == rg::TimingMode::Selected)
            {
                target.name = std::string_view(
                    name.data(), std::find(name.begin(), name.end(), '\0') - name.begin());
                if (target.name.empty())
                {
                    request.mode = rg::TimingMode::Off;
                }
                else
                {
                    request.targets = {&target, 1};
                }
            }
        };
        m_SceneTarget.occurrence = recording.sceneOccurrence;
        m_OutputTarget.occurrence = recording.outputOccurrence;
        configure(m_SceneTiming, m_SceneTarget, m_Recording.scene);
        configure(m_OutputTiming, m_OutputTarget, m_Recording.output);
        m_Enabled = recording.cpu.scopes || recording.cpu.counters ||
                    m_SceneTiming.mode != rg::TimingMode::Off ||
                    m_OutputTiming.mode != rg::TimingMode::Off;
        ++m_Version;
    }

    void ViewerProfile::Begin(std::optional<p::HostTiming> host)
    {
        ++m_Step;
        if (!m_Enabled)
        {
            return;
        }
        Require(!m_Active && m_History.Pending() < kOutstanding, "Unsettled profile budget");
        m_Writer.Begin(m_Scene);
        m_Active = true;
        m_Sample = {};
        m_Current = {};
        m_Sample.configuration = m_Version;
        m_Sample.step = m_Step;
        m_Sample.host = host;
        m_Sample.key = {m_Writer.Run(), 1, Scene()->graph.operation};
        Scene()->timing = m_SceneTiming.mode == rg::TimingMode::Off ? nullptr : &m_SceneTiming;
        m_Root.emplace(m_Writer.cpu, [this]() noexcept { return m_Writer.operationScope; });
    }

    void ViewerProfile::Submitted(const render::SceneViewReceipt& frame,
                                  const render::SceneViewDesc& view,
                                  const std::optional<render::GeometryWorkRequest>& request)
    {
        if (!m_Active)
        {
            return;
        }
        const auto& receipt = frame.publication;
        auto& sample = m_Sample;
        DescribeGraph(sample.sceneGraph, Scene()->graph, m_SceneTiming);
        Require(m_Queue.Owns(receipt.point) &&
                    sample.sceneGraph.id.point == receipt.point.GetValue() &&
                    sample.sceneGraph.id.submission,
                "Unrelated scene submission");
        sample.attempt = p::Attempt::Submitted;
        sample.scene = receipt.sceneId;
        sample.sequence = receipt.sequence;
        sample.revision = receipt.revision;
        sample.color = frame.color.GetContentRevision();
        sample.uploadBytes = receipt.uploadBytes;
        sample.uploads = receipt.uploadCounts;
        sample.draws = frame.raster.draws;
        sample.triangles = frame.raster.triangles;
        sample.width = view.extent.width;
        sample.height = view.extent.height;
        sample.verticalFovRadians = view.verticalFovRadians;
        sample.nearPlaneMeters = view.nearPlaneMeters;
        sample.worldToView = math::ToColumnMajorArray(view.worldToView);
        if (request)
        {
            sample.workCapacity = request->capacity;
            sample.frustumCulling = request->frustumCulling;
            sample.detailed = request->inspection == render::GeometryWorkInspection::Detailed;
        }
        m_Raster = frame.raster;
        m_Current.receipt = receipt;
        m_Current.receipt->graphDiagnostics = {};
        m_Current.request = request;
        m_Current.view = view;
        using Status = render::GeometryWorkObservationStatus;
        sample.work.state = frame.geometryWorkStatus == Status::Submitted    ? State::Pending
                            : frame.geometryWorkStatus == Status::BudgetFull ? State::BudgetFull
                                                                             : State::NotSelected;
    }

    void ViewerProfile::Skipped(rhi::AcquireStatus status)
    {
        if (m_Active)
        {
            using enum rhi::AcquireStatus;
            m_Sample.acquireSkip = status == NotReady  ? p::AcquireSkip::NotReady
                                   : status == Timeout ? p::AcquireSkip::Timeout
                                                       : p::AcquireSkip::OutOfDate;
        }
    }

    void ViewerProfile::Imported(rhi::SyncPoint producer, uint64_t color)
    {
        if (m_Active)
        {
            Require(m_Queue.Owns(producer) && producer.GetValue() == m_Sample.sceneGraph.id.point &&
                        color == m_Sample.color,
                    "Wrong scene color producer");
            m_Sample.producerPoint = producer.GetValue();
            m_Sample.producerColor = color;
        }
    }

    p::Handle ViewerProfile::Finish(p::Presentation status)
    {
        if (!m_Active)
        {
            return {};
        }
        auto& sample = m_Sample;
        m_Root.reset();
        const auto* receipt = m_Current.receipt ? &*m_Current.receipt : nullptr;
        if (m_Recording.cpu.scopes || m_Recording.cpu.counters)
        {
            sample.valid =
                sample.CopyCpu(m_Writer.EndBlock(m_Scene, receipt, receipt ? &m_Raster : nullptr));
        }
        m_Active = false;
        if (!receipt)
        {
            const auto& result = m_Writer.Scene()->graph.result;
            DescribeGraph(sample.sceneGraph, m_Writer.Scene()->graph, m_SceneTiming);
            sample.attempt = result.status == rg::ExecutionStatus::None ? p::Attempt::Rejected
                                                                        : sample.sceneGraph.attempt;
            sample.valid = false;
        }
        DescribeGraph(sample.outputGraph, *m_Writer.Output(), m_OutputTiming);
        if (sample.outputGraph.id.point)
        {
            if (status != p::Presentation::Failed)
            {
                Require(sample.producerPoint && sample.producerColor == sample.color,
                        "Missing color import");
            }
            sample.presentation = status;
        }
        sample.valid &= status != p::Presentation::Failed;
        const auto handle = m_History.Append(sample);
        Require(handle.has_value(), "Profile history admission failed");
        if (sample.Pending())
        {
            auto it = std::ranges::find_if(m_Matches,
                                           [&](const auto& entry)
                                           {
                                               const auto* old = m_History.Find(entry.handle);
                                               return !old || !old->Pending();
                                           });
            Require(it != m_Matches.end(), "Missing profile delivery reservation");
            m_Current.handle = *handle;
            *it = std::move(m_Current);
        }
        return *handle;
    }

    p::Presentation ViewerProfile::Describe(rhi::PresentStatus status)
    {
        if (status == rhi::PresentStatus::Presented)
        {
            return p::Presentation::Presented;
        }
        return status == rhi::PresentStatus::OutOfDate ? p::Presentation::OutOfDate
                                                       : p::Presentation::Suboptimal;
    }

    void ViewerProfile::Presented(uint64_t scene, uint64_t sequence, rhi::SyncPoint point,
                                  rhi::PresentStatus status)
    {
        for (const auto& entry : m_Matches)
        {
            const auto* sample = m_History.Find(entry.handle);
            if (sample && sample->presentation == p::Presentation::Pending &&
                sample->scene == scene && sample->sequence == sequence && m_Queue.Owns(point) &&
                sample->outputGraph.id.point == point.GetValue())
            {
                Require(m_History.Present(entry.handle, sample->outputGraph.id, Describe(status)),
                        "Duplicate output presentation");
                return;
            }
        }
    }

    void ViewerProfile::CollectGpu()
    {
        while (m_Timings.Pending())
        {
            auto result = m_Timings.Poll();
            if (!result)
            {
                break;
            }
            bool matched = false;
            for (const auto& entry : m_Matches)
            {
                const auto* sample = m_History.Find(entry.handle);
                const auto& key = result->key;
                if (!sample || sample->key.run != key.run || sample->key.operation != key.operation)
                {
                    continue;
                }
                const bool output = sample->outputGraph.id.graph == key.graph;
                auto record = output ? sample->outputGraph : sample->sceneGraph;
                if (!result->point || !m_Queue.Owns(*result->point) ||
                    record.id !=
                        p::Submission{key.graph, key.submission, result->point->GetValue(), 1, 1})
                {
                    break;
                }
                record.collected = m_Step;
                record.collectedNs = CollectionTime();
                Decode(record, *result);
                matched = m_History.DeliverGpu(entry.handle, output, record);
                break;
            }
            Require(matched, "Unmatched GPU timing delivery");
        }
    }

    void ViewerProfile::Receive(const render::ScenePollResult& batch)
    {
        // Resolve the whole batch before logging, validation callbacks or latest-value updates.
        std::array<const Match*, kViewerWorkGroups> matches{};
        std::array<p::WorkRecord, kViewerWorkGroups> records{};
        Require(batch.geometryWork.size() <= matches.size(), "Unexpected work batch size");
        for (size_t i = 0; i < batch.geometryWork.size(); ++i)
        {
            const auto& result = batch.geometryWork[i];
            for (const auto& entry : m_Matches)
            {
                const auto* sample = m_History.Find(entry.handle);
                if (!sample || sample->work.state != State::Pending || !entry.receipt ||
                    !SameSubmission(result.publication, *entry.receipt, m_Queue))
                {
                    continue;
                }
                matches[i] = &entry;
                records[i] = entry.request && MatchesWork(result, *entry.receipt, entry.view,
                                                          *entry.request, m_Queue)
                                 ? Project(result, m_Step)
                                 : p::WorkRecord{State::InvalidIdentity, m_Step};
                records[i].collectedNs = CollectionTime();
                break;
            }
        }
        for (size_t i = 0; i < batch.geometryWork.size(); ++i)
        {
            if (matches[i])
            {
                const auto handle = matches[i]->handle;
                if (const auto* sample = m_History.Find(handle))
                {
                    m_History.DeliverWork(handle, sample->sceneGraph.id, records[i]);
                }
            }
        }
        if (batch.settlement.diagnostic &&
            batch.settlement.diagnostic->kind == render::SceneSessionErrorKind::Terminal)
        {
            for (const auto& entry : m_Matches)
            {
                const auto* sample = m_History.Find(entry.handle);
                if (sample && sample->work.state == State::Pending)
                {
                    p::WorkRecord failure{State::ReadFailed, m_Step};
                    failure.collectedNs = CollectionTime();
                    m_History.DeliverWork(entry.handle, sample->sceneGraph.id, failure);
                }
            }
        }
    }

    render::ScenePollResult& ViewerProfile::Poll(render::SceneSession& session,
                                                 p::HostSpan* delivery)
    {
        session.PollInto(m_Buffer);
        const auto start = delivery ? CollectionTime() : 0;
        Receive(m_Buffer);
        CollectGpu();
        if (delivery)
        {
            delivery->nanoseconds += CollectionTime() - start;
            ++delivery->calls;
        }
        return m_Buffer;
    }
}
