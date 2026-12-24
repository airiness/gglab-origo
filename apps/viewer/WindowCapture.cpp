#include "WindowCapture.h"

#include "SceneEvidence.h"
#include "ViewerDiagnostics.h"
#include "WindowOutput.h"

#include <origo/app/ExecutionRun.h>

#include <origo/core/Require.h>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace origo::viewer
{
    uint64_t ObservationTime() noexcept
    {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count());
    }

    const char* DecisionName(capture::Decision decision) noexcept
    {
        using enum capture::Decision;
        switch (decision)
        {
        case Granted:
            return "granted";
        case WrongTarget:
            return "wrong-target";
        case Conflict:
            return "conflict";
        case Locked:
            return "locked";
        case NotLoaded:
            return "not-loaded";
        case Unsupported:
            return "unsupported";
        case OverLimit:
            return "over-limit";
        case Busy:
            return "busy";
        case AllocationFailed:
            return "allocation-failed";
        case Expired:
            return "expired";
        case Cancelled:
            return "cancelled";
        case Failed:
            return "failed";
        case Unknown:
            return "unknown";
        }
        return "unknown";
    }

    namespace
    {
        using capture::Delivery;
        using capture::Presentation;
        using Json = nlohmann::json;

        // Diagnostic history keeps a short execution window and a smaller cache of prefixes.
        constexpr size_t kPrefixItems = 64;
        constexpr size_t kPrefixSlots = 8;
        constexpr size_t kHolds = 4, kVersions = 8;
        constexpr capture::RetentionBudget kRetention{
            kHolds, kVersions, 16, kPrefixItems,
            16 * 1024 + (kHolds + kVersions) * sizeof(capture::SceneEvidence)};
        constexpr size_t kChanges = 256;
        constexpr size_t kSummaryBytes = 64 * 1024;
        constexpr size_t kPrefixBytes = kPrefixSlots * kPrefixItems * sizeof(capture::WorkItem);

        capture::Publication Origin(const render::ScenePublishReceipt& receipt) noexcept
        {
            return {receipt.sceneId, receipt.sequence, receipt.revision};
        }

        capture::Decision Admission(render::WorkAdmission admission)
        {
            using enum render::WorkAdmission;
            switch (admission)
            {
            case Available:
                return capture::Decision::Granted;
            case NotLoaded:
                return capture::Decision::NotLoaded;
            case Busy:
                return capture::Decision::Busy;
            case OverLimit:
                return capture::Decision::OverLimit;
            case AllocationFailed:
                return capture::Decision::AllocationFailed;
            case Unsupported:
                return capture::Decision::Unsupported;
            }
            return capture::Decision::Unsupported;
        }

        Json DescribeItems(std::span<const capture::WorkItem> keys)
        {
            auto list = Json::array();
            for (const auto& key : keys)
            {
                list.push_back({{"instanceSlot", key.instanceSlot},
                                {"sectionIndex", key.sectionIndex},
                                {"instanceGeneration", key.instanceGeneration},
                                {"geometryGeneration", key.geometryGeneration}});
            }
            return list;
        }

        Json DescribeOnce(const capture::WorkObservation& once, const capture::WorkJob& job,
                          const std::optional<WindowCapture::WorkResource>& resource)
        {
            using enum capture::Decision;
            const auto decision = job.state == capture::JobState::Cancelled ? Cancelled
                                  : job.work == Granted ? job.companion.value_or(Granted)
                                                        : job.work;
            const auto graph =
                job.state == capture::JobState::Rejected ? std::nullopt : once.Bound();
            const auto prefix = once.Items(job.demand.reader);
            Json event = {{"event", "work-once"},
                          {"run", once.Target().run},
                          {"operation", once.Target().operation},
                          {"reader", job.demand.reader},
                          {"capacity", once.Target().capacity},
                          {"decision", DecisionName(decision)},
                          {"requiredBytes", once.Bytes() ? Json(once.Bytes()) : Json(nullptr)},
                          {"submission", graph ? Json(graph->submission) : Json(nullptr)},
                          {"point", graph ? Json(graph->point) : Json(nullptr)},
                          {"complete", job.state == capture::JobState::Complete},
                          {"released", once.State() == capture::BatchState::Released},
                          {"list", prefix ? DescribeItems(*prefix) : Json(nullptr)}};
            if (resource && job.companion == Granted && job.state == capture::JobState::Complete)
            {
                const auto& first = resource->first;
                Json item = {{"pass", resource->pass},
                             {"resource", first.version.resource},
                             {"offsetBytes", 0},
                             {"sizeBytes", sizeof(first.words)}};
                if (resource->after)
                {
                    item["target"] = "append-counts";
                    item["before"] = {{"version", first.version.version}, {"words", first.words}};
                    item["after"] = {{"version", resource->after->version.version},
                                     {"words", resource->after->words}};
                }
                else
                {
                    const bool counts =
                        resource->target == render::WorkCaptureTarget::CountsBeforeFinalize;
                    item["target"] = counts ? "counts" : "bucket";
                    item["position"] = counts ? "before" : "after";
                    item["version"] = first.version.version;
                    item["words"] = first.words;
                }
                event["resource"] = std::move(item);
            }
            return event;
        }

    }

    const char* DeliveryName(Delivery state)
    {
        switch (state)
        {
        case Delivery::NotSelected:
            return "not-selected";
        case Delivery::BudgetFull:
            return "budget-full";
        case Delivery::Pending:
            return "pending";
        case Delivery::Available:
            return "available";
        case Delivery::Failed:
            return "failed";
        }
        std::terminate();
    }

    const char* PresentationName(Presentation state)
    {
        switch (state)
        {
        case Presentation::None:
            return "no-output";
        case Presentation::Offscreen:
            return "offscreen";
        case Presentation::Pending:
            return "pending";
        case Presentation::Presented:
            return "presented";
        case Presentation::Suboptimal:
            return "suboptimal";
        case Presentation::OutOfDate:
            return "out-of-date";
        case Presentation::Failed:
            return "failed";
        }
        std::terminate();
    }

    const char* AcquireName(const capture::Submission& row)
    {
        using Skip = capture::AcquireSkip;
        return row.skipped == Skip::NotReady    ? "not-ready"
               : row.skipped == Skip::Timeout   ? "timeout"
               : row.skipped == Skip::OutOfDate ? "out-of-date"
               : row.output                     ? "acquired"
                                                : "unknown";
    }

    namespace
    {
        Json Describe(const capture::SubmittedGraph& graph)
        {
            return {{"graph", graph.id.graph},
                    {"submission", graph.id.submission},
                    {"point", graph.id.point},
                    {"timing", DeliveryName(graph.timing)},
                    {"ns", graph.nanoseconds ? Json(*graph.nanoseconds) : Json(nullptr)}};
        }
    }

    WindowCapture::WindowCapture(const rhi::Queue& queue, size_t records)
        : m_Queue(queue), m_Ids(app::NewExecutionRun()),
          m_Index(m_Ids.Run(),
                  {records, kChanges, kSummaryBytes, kPrefixSlots, kPrefixItems, kPrefixBytes,
                   kHistoryRecords * sizeof(capture::SceneEvidence)},
                  kRetention)
    {
    }

    void WindowCapture::Begin(render::SceneExecution*& scene,
                              rendergraph::ExecutionObservation*& output)
    {
        // A recording Profiler already supplied both observations from our shared ID source.
        if (!scene)
        {
            const auto operation = m_Ids.Next();
            scene = &m_Scene.emplace(render::SceneExecution{{m_Ids, operation}});
            output = &m_Output.emplace(rendergraph::ExecutionObservation{m_Ids, operation});
        }
    }

    capture::WorkOffer WindowCapture::InspectWork(const render::SceneSession& session,
                                                  const render::SceneExecution& execution,
                                                  const render::SceneViewDesc& view,
                                                  std::optional<render::GeometryWorkRequest> base,
                                                  bool locked) const
    {
        capture::WorkTarget target{execution.graph.ids.Run(), execution.graph.operation, 0,
                                   base && base->frustumCulling};
        if (target.run != m_Ids.Run() || !base ||
            base->inspection != render::GeometryWorkInspection::Statistics)
        {
            return {target, capture::Decision::Unsupported, 0};
        }
        base->inspection = render::GeometryWorkInspection::Detailed;
        const auto status = session.InspectGeometryWork(view, *base);
        target.capacity = status.capacity;
        return {target, locked ? capture::Decision::Locked : Admission(status.admission),
                status.requiredBytes.value_or(0)};
    }

    capture::WorkObservation& WindowCapture::StartWork(capture::WorkTarget target)
    {
        core::Require(CanStartWork() && target.run == m_Ids.Run(), "invalid Work target");
        m_Reported = false;
        m_Target.reset();
        m_Resource.reset();
        return m_Once.emplace(target);
    }

    render::WorkCaptureRequest WindowCapture::PrepareResource(render::WorkCaptureTarget target,
                                                              rendergraph::CapturePool& pool)
    {
        core::Require(m_Once && m_Once->NeedsCompanion() && !m_Target, "invalid Work capture");
        m_Target = target;
        return {target, pool, m_Once->RequiresCompanionForWork()};
    }

    void WindowCapture::ResolveUpgrade(render::SceneViewReceipt& frame,
                                       render::GeometryWorkRequest& actual) noexcept
    {
        using enum rendergraph::CaptureErrorCode;
        using capture::Decision;
        if (frame.rejectedUpgrade)
        {
            actual.inspection = render::GeometryWorkInspection::Statistics;
            if (m_Once->RejectWork(Admission(*frame.rejectedUpgrade)))
            {
                return;
            }
        }
        else if (!m_Target)
        {
            return;
        }
        else if (const auto* error =
                     std::get_if<rendergraph::CaptureDiagnostic>(&frame.workCapture))
        {
            const auto reason = error->code == AllocationFailed ? Decision::AllocationFailed
                                : error->code != BudgetExceeded ? Decision::Unsupported
                                : error->busy                   ? Decision::Busy
                                                                : Decision::OverLimit;
            if (m_Once->RequiresCompanionForWork())
            {
                actual.inspection = render::GeometryWorkInspection::Statistics;
            }
            if (m_Once->RejectCompanion(reason))
            {
                return;
            }
        }
        else
        {
            using enum rendergraph::PassBoundary;
            const auto matches =
                [&](const rendergraph::CaptureReadback& ticket, rendergraph::PassBoundary position)
            {
                const auto point = ticket.GetPoint();
                const auto& copy = ticket.GetCapture();
                return point && m_Queue.Owns(*point) &&
                       point->GetValue() == frame.publication.point.GetValue() &&
                       copy.position == position &&
                       copy.range == rendergraph::ResourceRange{rhi::BufferRange{0, kHeaderBytes}};
            };
            if (m_Target == render::WorkCaptureTarget::CountsAroundAppend)
            {
                if (auto* pair = std::get_if<render::WorkCapturePair>(&frame.workCapture))
                {
                    const auto& before = pair->before.GetCapture();
                    const auto& after = pair->after.GetCapture();
                    if (matches(pair->before, Before) && matches(pair->after, After) &&
                        before.pass == after.pass &&
                        before.version.resource == after.version.resource &&
                        after.version.version == before.version.version + 1)
                    {
                        m_Ticket.emplace(std::move(pair->before));
                        m_AfterTicket.emplace(std::move(pair->after));
                        return;
                    }
                }
            }
            else if (auto* ticket = std::get_if<rendergraph::CaptureReadback>(&frame.workCapture))
            {
                if (matches(*ticket, m_Target == render::WorkCaptureTarget::CountsBeforeFinalize
                                         ? Before
                                         : After))
                {
                    m_Ticket.emplace(std::move(*ticket));
                    return;
                }
            }
        }
        ++m_Rejected;
        m_Once->Isolate();
    }

    void WindowCapture::ReadResource(capture::GraphId id) noexcept
    {
        // Work delivery proves completion on this same graphics point. A failed
        // read only affects interested readers and never resubmits the scene.
        const auto read = [&](rendergraph::CaptureReadback& ticket) -> std::optional<WorkHeader>
        {
            auto result = ticket.Read();
            if (const auto* data = std::get_if<rendergraph::CaptureData>(&result))
            {
                if (data->bytes.size() == kHeaderBytes)
                {
                    WorkHeader header{data->capture.version};
                    std::memcpy(header.words.data(), data->bytes.data(), sizeof(header.words));
                    return header;
                }
            }
            else
            {
                const auto kind = std::get<rhi::RhiError>(result).kind;
                if (kind == rhi::RhiErrorKind::DeviceLost ||
                    kind == rhi::RhiErrorKind::ExecutionUnknown)
                {
                    m_Once->Isolate();
                }
            }
            return {};
        };
        try
        {
            // Publish an update only after both tickets have been consumed.
            const auto pass = m_Ticket->GetCapture().pass;
            if (const auto first = read(*m_Ticket))
            {
                const auto after = m_AfterTicket ? read(*m_AfterTicket) : std::nullopt;
                if (!m_AfterTicket || after)
                {
                    m_Resource.emplace(*m_Target, pass, *first, after);
                }
            }
        }
        catch (const std::bad_alloc&)
        {
            // No CPU result. Drop the tickets after the completed GPU use.
        }
        if (m_Once->State() == capture::BatchState::Isolated)
        {
            return;
        }
        m_Ticket.reset();
        m_AfterTicket.reset();
        if (!m_Once->Other(id, m_Resource.has_value(), ObservationTime()))
        {
            ++m_Rejected;
        }
    }

    void WindowCapture::SubmissionFailed(const render::SceneExecution& execution,
                                         render::SceneSessionErrorKind error) noexcept
    {
        if (m_Once && m_Once->Target().operation == execution.graph.operation)
        {
            if (error == render::SceneSessionErrorKind::Terminal)
            {
                m_Once->Isolate();
            }
            else
            {
                // SceneSession cancels this batch. The host's next frame is a new attempt.
                m_Once->Abort(error == render::SceneSessionErrorKind::CancellationPending);
            }
        }
    }

    void WindowCapture::Settled(const render::SceneSettlement& settlement) noexcept
    {
        if (settlement.diagnostic &&
            settlement.diagnostic->kind == render::SceneSessionErrorKind::Terminal)
        {
            // No further Work can arrive. Leave the GPU tickets isolated with their owner.
            if (m_Once)
            {
                m_Once->Isolate();
            }
            for (auto& record : m_Records)
            {
                if (record && record->publication &&
                    record->DeliverWork(*record->publication, record->primary.id.point,
                                        std::nullopt))
                {
                    Update(*record);
                }
            }
        }
        else if (m_Once && !settlement.cancellationPending)
        {
            m_Once->Cancelled();
        }
    }

    const WindowCapture::Record*
    WindowCapture::Submitted(const render::SceneViewReceipt& frame,
                             const render::SceneExecution& execution,
                             const render::SceneOverrideEdit* edit) noexcept
    {
        const auto graph =
            app::CaptureGraph(m_Queue, frame.publication.point, execution.graph, execution.timing);
        const auto slot = std::ranges::find_if(m_Records, [](const auto& item) { return !item; });
        if (!graph || graph->id.run != m_Ids.Run() || slot == m_Records.end())
        {
            if (m_Once && m_Once->Target().operation == execution.graph.operation)
            {
                m_Once->Isolate();
            }
            ++m_Rejected;
            return nullptr;
        }
        using Status = render::GeometryWorkObservationStatus;
        const auto work = frame.geometryWorkStatus == Status::Submitted    ? Delivery::Pending
                          : frame.geometryWorkStatus == Status::BudgetFull ? Delivery::BudgetFull
                                                                           : Delivery::NotSelected;
        if (m_Once && m_Once->State() == capture::BatchState::Recording &&
            m_Once->Target().operation == execution.graph.operation)
        {
            if (!m_Once->Submitted(graph->id) || work != Delivery::Pending)
            {
                m_Once->Isolate();
                ++m_Rejected;
            }
        }
        const auto& row = slot->emplace(capture::Submission{
            *graph, frame.color.GetContentRevision(), Origin(frame.publication), work});
        std::optional<capture::SceneEvidence> scene;
        // A rejected required copy may leave no one-shot reader bound to the
        // fallback. Attribute the refusal to the same attempt, never to a later one.
        const bool resource = m_Target && m_Once && m_Once->Target().run == graph->id.run &&
                              m_Once->Target().operation == graph->id.operation;
        if (resource || !std::holds_alternative<std::monostate>(frame.publication.bindingInputs))
        {
            scene = ProjectScene(graph->id, frame.publication, edit);
            if (resource)
            {
                using Target = render::WorkCaptureTarget;
                using enum capture::ResourceTarget;
                scene->target = *m_Target == Target::CountsAroundAppend     ? CountsAroundAppend
                                : *m_Target == Target::CountsBeforeFinalize ? CountsBeforeFinalize
                                                                            : BucketAfterFinalize;
                scene->resource = m_Ticket ? Delivery::Pending : Delivery::Failed;
            }
        }
        if (!m_Index.Append(row, scene ? &*scene : nullptr))
        {
            ++m_Rejected;
            return nullptr;
        }
        return &row;
    }

    void WindowCapture::Update(const Record& row,
                               std::optional<std::span<const capture::WorkItem>> prefix,
                               const capture::SceneResults* results) noexcept
    {
        // An older, evicted operation can still settle once via Drain.
        if (m_Index.Tracked(row.primary.id) && !m_Index.Update(row, prefix, results))
        {
            ++m_Rejected;
        }
    }

    WindowCapture::Record* WindowCapture::Find(capture::Publication publication,
                                               rhi::SyncPoint point) noexcept
    {
        for (auto& record : m_Records)
        {
            if (record && record->publication == publication &&
                record->primary.id.point == point.GetValue() && m_Queue.Owns(point))
            {
                return &*record;
            }
        }
        return nullptr;
    }

    void WindowCapture::Skipped(const render::ScenePublishReceipt& scene,
                                rhi::AcquireStatus skip) noexcept
    {
        if (auto* record = Find(Origin(scene), scene.point))
        {
            using Skip = capture::AcquireSkip;
            record->skipped = skip == rhi::AcquireStatus::NotReady  ? Skip::NotReady
                              : skip == rhi::AcquireStatus::Timeout ? Skip::Timeout
                                                                    : Skip::OutOfDate;
            Update(*record);
        }
        else
        {
            ++m_Rejected;
        }
    }

    void WindowCapture::Output(const OutputSubmission& output,
                               const rendergraph::ExecutionObservation& execution,
                               const rendergraph::TimingRequest* timing) noexcept
    {
        auto* record =
            Find({output.scene, output.sceneSequence, output.revision}, output.scenePoint);
        const auto graph = app::CaptureGraph(m_Queue, output.point, execution, timing);
        if (!record || !graph ||
            !record->BindOutput(*graph, output.scenePoint.GetValue(), output.colorRevision, true))
        {
            ++m_Rejected;
            return;
        }
        Update(*record);
    }

    void WindowCapture::Presented(const OutputSubmission& output) noexcept
    {
        auto* record =
            Find({output.scene, output.sceneSequence, output.revision}, output.scenePoint);
        const auto status = output.presentation;
        const auto result = !status                                     ? Presentation::Failed
                            : *status == rhi::PresentStatus::Presented  ? Presentation::Presented
                            : *status == rhi::PresentStatus::Suboptimal ? Presentation::Suboptimal
                                                                        : Presentation::OutOfDate;
        if (!record || !record->output || !m_Queue.Owns(output.point) ||
            record->output->id.point != output.point.GetValue() ||
            !record->Present(record->output->id, result))
        {
            ++m_Rejected;
            return;
        }
        Update(*record);
    }

    void WindowCapture::Work(const render::GeometryWorkResult& result) noexcept
    {
        // WorkHistory has already verified the original queue, view and request.
        const auto origin = Origin(result.publication);
        auto* record = Find(origin, result.publication.point);
        const auto* stats = std::get_if<render::GeometryWorkStatistics>(&result.value);
        const auto* details = std::get_if<render::GeometryWorkDetails>(&result.value);
        if (details)
        {
            stats = &details->statistics;
        }
        std::optional<capture::WorkCounts> counts;
        if (stats && stats->observedSequence == origin.sequence)
        {
            counts.emplace(stats->requestedCount, stats->effectiveCount);
        }
        if (!record || !record->DeliverWork(origin, result.publication.point.GetValue(), counts))
        {
            ++m_Rejected;
            return;
        }
        std::optional<capture::SceneResults> evidence;
        if (const auto* scene = m_Index.Scene(record->primary.id))
        {
            evidence = ProjectResults(*scene, counts ? stats : nullptr, details);
        }
        const auto receive = [&](std::span<const capture::WorkItem> prefix)
        {
            const auto id = record->primary.id;
            if (m_Once && m_Once->Bound() == id)
            {
                if (m_Ticket)
                {
                    ReadResource(id);
                    if (evidence && m_Resource)
                    {
                        const auto sample = [&](const WorkHeader& h)
                        {
                            return capture::HeaderSample{m_Resource->pass, h.version.resource,
                                                         h.version.version, h.words};
                        };
                        if (m_Resource->target == render::WorkCaptureTarget::BucketAfterFinalize)
                        {
                            evidence->after = sample(m_Resource->first);
                        }
                        else
                        {
                            evidence->before = sample(m_Resource->first);
                        }
                        if (m_Resource->after)
                        {
                            evidence->after = sample(*m_Resource->after);
                        }
                    }
                    if (m_Once->State() == capture::BatchState::Isolated)
                    {
                        return;
                    }
                }
                // The graphics-only SceneSession has already unmapped and transferred
                // this group. A reader can keep the CPU prefix without pinning the GPU.
                if (!m_Once->Work(id, details ? counts : std::nullopt, prefix, ObservationTime()) ||
                    (!m_Once->NeedsCompanion() && !m_Once->Retire({id.point}, false)))
                {
                    ++m_Rejected;
                }
            }
        };
        if (!details || !counts)
        {
            receive({});
            Update(*record, {}, evidence ? &*evidence : nullptr);
            return;
        }
        // Only copy the verified effective prefix. An oversized list retains its counts.
        std::array<capture::WorkItem, kPrefixItems> keys;
        const size_t count = counts->effective;
        if (count <= keys.size() && count <= details->list.size())
        {
            for (size_t i = 0; i < count; ++i)
            {
                const auto& key = details->list[i];
                keys[i] = {key.instanceSlot, key.sectionIndex, key.instanceGeneration,
                           key.geometryGeneration};
            }
            receive(std::span{keys}.first(count));
            Update(*record, std::span{keys}.first(count), evidence ? &*evidence : nullptr);
        }
        else if (count > keys.size())
        {
            receive({});
            Update(*record, std::span<const capture::WorkItem>{}, evidence ? &*evidence : nullptr);
        }
        else
        {
            ++m_Rejected;
            receive({});
            Update(*record, {}, evidence ? &*evidence : nullptr);
        }
    }

    void WindowCapture::Timing(const rendergraph::GpuTimingResult& result,
                               std::optional<double> ns) noexcept
    {
        for (auto& record : m_Records)
        {
            if (record && app::CaptureTiming(*record, m_Queue, result, ns))
            {
                Update(*record);
                return;
            }
        }
        ++m_Rejected;
    }

    Json DescribeSubmission(const capture::Submission& row)
    {
        const auto& origin = *row.publication;
        return {{"event", "submission-evidence"},
                {"run", row.primary.id.run},
                {"operation", row.primary.id.operation},
                {"queue", "graphics"},
                {"scene", origin.scene},
                {"revision", origin.revision},
                {"sequence", origin.sequence},
                {"colorRevision", row.colorRevision},
                {"primary", Describe(row.primary)},
                {"acquire", AcquireName(row)},
                {"output", row.output ? Describe(*row.output) : Json(nullptr)},
                {"presentation", PresentationName(row.presentation)},
                {"work", DeliveryName(row.work)},
                {"requested", row.counts ? Json(row.counts->requested) : Json(nullptr)},
                {"effective", row.counts ? Json(row.counts->effective) : Json(nullptr)}};
    }

    namespace
    {
        Json DescribeHistory(const capture::EvidenceIndex& history)
        {
            const auto head = history.Head();
            const auto& use = history.Usage();
            Json rows = Json::array();
            std::array<capture::IndexedEvidence, 8> batch{};
            capture::BrowseCursor cursor{head};
            for (;;)
            {
                const auto page = history.Browse(cursor, batch);
                for (const auto& row : std::span{batch}.first(page.written))
                {
                    const auto& id = row.submission.primary.id;
                    Json item = {{"evidence", DescribeSubmission(row.submission)},
                                 {"profile", nullptr},
                                 {"list", nullptr}};
                    if (row.profile)
                    {
                        const auto& link = *row.profile;
                        item["profile"] = {{"generation", link.generation},
                                           {"position", link.position},
                                           {"recovered", link.recovered},
                                           {"step", link.step},
                                           {"draws", link.draws},
                                           {"triangles", link.triangles},
                                           {"valid", link.valid}};
                    }
                    using State = capture::PayloadState;
                    item["payload"] = row.payload == State::Available  ? "available"
                                      : row.payload == State::Expired  ? "expired"
                                      : row.payload == State::TooLarge ? "too-large"
                                                                       : "absent";
                    if (row.payload == State::Available)
                    {
                        std::array<capture::WorkItem, kPrefixItems> keys;
                        const auto n = history.ReadWork(id, 0, keys).value();
                        item["list"] = DescribeItems(std::span{keys}.first(n));
                    }
                    rows.push_back(std::move(item));
                }
                cursor = page.next;
                if (!page.more)
                {
                    break;
                }
            }
            return {{"rows", std::move(rows)},
                    {"position", head.position},
                    {"evicted", use.evicted},
                    {"evictedThrough", use.evictedThrough},
                    {"rejected", use.rejected},
                    {"profileGaps", use.profileGaps},
                    {"peakRecords", use.peakRecords},
                    {"summaryReservation", use.reservedSummaryBytes},
                    {"sceneReservation", use.reservedSceneBytes},
                    {"payloadReservation", use.reservedPayloadBytes},
                    {"payloadBytes", use.payloadBytes},
                    {"peakPayloadBytes", use.peakPayloadBytes},
                    {"payloadEvicted", use.payloadEvicted},
                    {"payloadRejected", use.payloadRejected}};
        }
    }

    void WindowCapture::Report(bool closing)
    {
        size_t pending = 0;
        Drain(
            [&](const Record& row)
            {
                pending += row.Pending();
                Emit(DescribeSubmission(row));
            },
            closing);
        if (m_Once && !m_Reported && (closing || m_Once->State() == capture::BatchState::Released))
        {
            // The host assigns consecutive reader IDs within one physical observation.
            for (uint64_t id = 1; const auto* reader = m_Once->Find(id); ++id)
            {
                Emit(DescribeOnce(*m_Once, *reader, m_Resource));
            }
            m_Reported = true;
        }
        if (closing)
        {
            Emit({{"event", "submission-settlement"},
                  {"run", m_Ids.Run()},
                  {"pending", pending},
                  {"rejected", m_Rejected},
                  {"history", DescribeHistory(m_Index)}});
        }
    }
}
