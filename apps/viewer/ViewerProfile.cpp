#include "ViewerProfile.h"
#include "ViewerDiagnostics.h"
#if ORIGO_VIEWER_CAPTURE
#include "WindowCapture.h"
#endif

#include <origo/app/GraphProfile.h>
#include <origo/core/Require.h>
#include <origo/math/Math.h>
#include <origo/render/SceneTable.h>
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
        using app::DescribeGraph;
        using core::Require;

        uint64_t CollectionTime()
        {
            using namespace std::chrono;
            return static_cast<uint64_t>(
                duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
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
                                 std::string_view mode, size_t members, size_t budgetBytes,
                                 uint32_t historyGroups, [[maybe_unused]] WindowCapture* capture,
                                 rendergraph::ExecutionIds* offscreenIds)
        : m_Queue(device.GetGraphicsQueue()), m_Scene(scene),
#if ORIGO_VIEWER_CAPTURE
          m_Capture(capture), m_Writer("profile", capture ? &capture->Ids() : offscreenIds),
#else
          m_Writer("profile", offscreenIds),
#endif
          m_History(m_Writer.Run(), 1,
                    app::ProfileHistoryBudget(historyGroups, kOutstanding, members, budgetBytes),
                    m_Writer.Definitions()),
          m_Timings(device, app::GraphTimingBudget(kTimingPages)),
          m_SceneTiming{m_Timings, rg::TimingMode::Off, {}, rg::TimingFallback::Skip},
          m_OutputTiming{m_Timings, rg::TimingMode::Off, {}, rg::TimingFallback::Skip}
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

    void ViewerProfile::BeforeWindowPoll()
    {
        Require(!m_Active, "Window poll requires an operation boundary");
        if (m_Recording.cpu.counters)
        {
            m_Writer.CountPollWork(m_Scene);
        }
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
        // The report has a fixed table order, independent of Render's scatter plan.
        using Table = render::SceneTable;
        static_assert(render::kSceneTables == std::array{Table::Instance, Table::Geometry,
                                                         Table::Material, Table::MaterialMap});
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
        else if (status == p::Presentation::Failed)
        {
            // No output was submitted, so there is no presentation state to exclude it.
            sample.valid = false;
        }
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

    void ViewerProfile::SettlePresentation(uint64_t scene, uint64_t sequence, rhi::SyncPoint point,
                                           std::optional<rhi::PresentStatus> status)
    {
        for (const auto& entry : m_Matches)
        {
            const auto* sample = m_History.Find(entry.handle);
            if (sample && sample->presentation == p::Presentation::Pending &&
                sample->scene == scene && sample->sequence == sequence && m_Queue.Owns(point) &&
                sample->outputGraph.id.point == point.GetValue())
            {
                const auto outcome = status ? Describe(*status) : p::Presentation::Failed;
                Require(m_History.Present(entry.handle, sample->outputGraph.id, outcome),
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
#if ORIGO_VIEWER_CAPTURE
                if (m_Capture)
                {
                    std::optional<double> graphNs;
                    matched = app::DeliverTiming(m_History, entry.handle, m_Queue, *result, m_Step,
                                                 CollectionTime(), &graphNs);
                    if (matched)
                    {
                        m_Capture->Timing(*result, graphNs);
                    }
                    break;
                }
#endif
                matched = app::DeliverTiming(m_History, entry.handle, m_Queue, *result, m_Step,
                                             CollectionTime());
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

    void ViewerProfile::Collect(const render::ScenePollResult& batch, p::HostSpan* delivery)
    {
        if (!Enabled() && !HasPending())
        {
            return;
        }
        const auto start = delivery ? CollectionTime() : 0;
        Receive(batch);
        CollectGpu();
        if (delivery)
        {
            delivery->nanoseconds += CollectionTime() - start;
            ++delivery->calls;
        }
    }
}
