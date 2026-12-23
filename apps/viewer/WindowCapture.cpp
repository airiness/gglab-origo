#include "WindowCapture.h"

#include "ViewerDiagnostics.h"
#include "WindowOutput.h"

#include <origo/app/ExecutionRun.h>

#include <algorithm>

namespace origo::viewer
{
    namespace
    {
        using capture::Delivery;
        using capture::Presentation;
        using Json = nlohmann::json;

        capture::Publication Origin(const render::ScenePublishReceipt& receipt) noexcept
        {
            return {receipt.sceneId, receipt.sequence, receipt.revision};
        }

        const char* StateName(Delivery state)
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

        Json Describe(const capture::SubmittedGraph& graph)
        {
            return {{"graph", graph.id.graph},
                    {"submission", graph.id.submission},
                    {"point", graph.id.point},
                    {"timing", StateName(graph.timing)},
                    {"ns", graph.nanoseconds ? Json(*graph.nanoseconds) : Json(nullptr)}};
        }
    }

    WindowCapture::WindowCapture(const rhi::Queue& queue)
        : m_Queue(queue), m_Ids(app::NewExecutionRun())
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

    void WindowCapture::Submitted(const render::SceneViewReceipt& frame,
                                  const render::SceneExecution& execution) noexcept
    {
        const auto graph =
            app::CaptureGraph(m_Queue, frame.publication.point, execution.graph, execution.timing);
        const auto slot = std::ranges::find_if(m_Records, [](const auto& item) { return !item; });
        if (!graph || graph->id.run != m_Ids.Run() || slot == m_Records.end())
        {
            ++m_Rejected;
            return;
        }
        using Status = render::GeometryWorkObservationStatus;
        const auto work = frame.geometryWorkStatus == Status::Submitted    ? Delivery::Pending
                          : frame.geometryWorkStatus == Status::BudgetFull ? Delivery::BudgetFull
                                                                           : Delivery::NotSelected;
        slot->emplace(capture::Submission{*graph, frame.color.GetContentRevision(),
                                          Origin(frame.publication), work});
    }

    WindowCapture::Record* WindowCapture::Find(capture::Publication publication,
                                               rhi::SyncPoint point) noexcept
    {
        for (auto& record : m_Records)
        {
            if (record && record->submission.publication == publication &&
                record->submission.primary.id.point == point.GetValue() && m_Queue.Owns(point))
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
            record->skipped = skip;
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
        if (!record || record->skipped || !graph ||
            !record->submission.BindOutput(*graph, output.scenePoint.GetValue(),
                                           output.colorRevision, true))
        {
            ++m_Rejected;
        }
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
        if (!record || !record->submission.output || !m_Queue.Owns(output.point) ||
            record->submission.output->id.point != output.point.GetValue() ||
            !record->submission.Present(record->submission.output->id, result))
        {
            ++m_Rejected;
        }
    }

    void WindowCapture::Work(const render::GeometryWorkResult& result) noexcept
    {
        // WorkHistory has already verified the original queue, view and request.
        const auto origin = Origin(result.publication);
        auto* record = Find(origin, result.publication.point);
        const auto* stats = std::get_if<render::GeometryWorkStatistics>(&result.value);
        if (const auto* details = std::get_if<render::GeometryWorkDetails>(&result.value))
        {
            stats = &details->statistics;
        }
        std::optional<capture::WorkCounts> counts;
        if (stats && stats->observedSequence == origin.sequence)
        {
            counts.emplace(stats->requestedCount, stats->effectiveCount);
        }
        if (!record ||
            !record->submission.DeliverWork(origin, result.publication.point.GetValue(), counts))
        {
            ++m_Rejected;
        }
    }

    void WindowCapture::Timing(const rendergraph::GpuTimingResult& result,
                               std::optional<double> ns) noexcept
    {
        for (auto& record : m_Records)
        {
            if (record && app::CaptureTiming(record->submission, m_Queue, result, ns))
            {
                return;
            }
        }
        ++m_Rejected;
    }

    void WindowCapture::Report(bool closing)
    {
        size_t pending = 0;
        Drain(
            [&](const Record& record)
            {
                const auto& row = record.submission;
                pending += row.Pending();
                const auto& origin = *row.publication;
                const auto skipped = record.skipped;
                const char* acquire =
                    skipped      ? (*skipped == rhi::AcquireStatus::NotReady  ? "not-ready"
                                    : *skipped == rhi::AcquireStatus::Timeout ? "timeout"
                                                                              : "out-of-date")
                    : row.output ? "acquired"
                                 : "unknown";
                Emit({{"event", "submission-evidence"},
                      {"run", row.primary.id.run},
                      {"operation", row.primary.id.operation},
                      {"queue", "graphics"},
                      {"scene", origin.scene},
                      {"revision", origin.revision},
                      {"sequence", origin.sequence},
                      {"colorRevision", row.colorRevision},
                      {"primary", Describe(row.primary)},
                      {"acquire", acquire},
                      {"output", row.output ? Describe(*row.output) : Json(nullptr)},
                      {"presentation", PresentationName(row.presentation)},
                      {"work", StateName(row.work)},
                      {"requested", row.counts ? Json(row.counts->requested) : Json(nullptr)},
                      {"effective", row.counts ? Json(row.counts->effective) : Json(nullptr)}});
            },
            closing);
        if (closing)
        {
            Emit({{"event", "submission-settlement"},
                  {"run", m_Ids.Run()},
                  {"pending", pending},
                  {"rejected", m_Rejected}});
        }
    }
}
