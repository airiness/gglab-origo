#include "WindowProfile.h"
#include "ViewerDiagnostics.h"
#include "WindowDiagnostics.h"
#include "WindowOutput.h"
#include "WindowTiming.h"

#include <origo/core/Require.h>
#include <origo/rhi/Device.h>

#include <chrono>
#include <format>
#include <imgui.h>

namespace origo::viewer
{
    using Json = nlohmann::json;

    WindowProfile::WindowProfile(rhi::Device& device, render::RenderScene& scene,
                                 const ViewOptions& options, const Json& deviceInfo,
                                 const WindowConditions& conditions, WindowCapture* capture)
        : m_Device(device), m_Scene(scene), m_Capture(capture), m_Diagnostics(options.diagnostics),
          m_FixedShot(options.shot.has_value()), m_Mesh(options.selection.mesh.has_value()),
          m_PacingLabel(conditions.pacing.pacing == app::FramePacing::FixedRate
                            ? std::format("Fixed Rate  {} Hz", conditions.pacing.targetHz)
                            : "Uncapped"),
          m_Measurement(deviceInfo, options.work, options.courtyard, options.diagnostics)
    {
        // The host rejects replacements with a different mode before recording resumes.
        m_PacingLabel += std::format("   VSync {}   Present {}", conditions.VsyncName(),
                                     PresentModeName(conditions.surface.presentMode));
        if (!options.profile.empty())
        {
            CreateProfile(options.profile);
            if (!options.displayMeasurement.empty())
            {
                m_DisplayMeasurement.emplace(options.displayMeasurement, m_Profiler, conditions);
            }
        }
    }

    void WindowProfile::CreateProfile(std::string_view mode)
    {
        m_Profile = std::make_unique<ViewerProfile>(
            m_Device, m_Scene, mode, ViewerProfile::kWindowMembers, ViewerProfile::kDefaultBudget,
            m_FixedShot ? ViewerProfile::kHistoryGroups : ViewerProfile::kInteractiveGroups,
            m_Capture);
        constexpr size_t kRetainedPairs = 4;
        constexpr devtools::GraphBudget kGraphBudget{kRetainedPairs * profiling::Sample::kGraphs,
                                                     devtools::GraphBudget::kDefaultBytes};
        m_Inspection.emplace(m_Profile->Records(), kGraphBudget);
    }

    void WindowProfile::Prepare(const WindowConditions& conditions, bool workEnabled, bool changed)
    {
        if (m_DisplayMeasurement)
        {
            core::Require(!changed, "Window changed during display measurement");
        }
        // Existing measurements must observe cutoffs even when no frame can start.
        if (!m_Profile && (m_ShowMeasure || m_PendingRecording))
        {
            CreateProfile("off");
        }
        if (m_Profile && (m_ShowMeasure || m_Measurement.Active()))
        {
            m_Measurement.Prepare(*m_Profile, m_Device.GetGraphicsQueue(), conditions, workEnabled,
                                  m_PendingRecording.has_value() || changed);
        }
        if (m_PendingRecording)
        {
            m_Profile->Configure(*m_PendingRecording);
            m_PendingRecording.reset();
        }
    }

    std::optional<devtools::GraphRole> BeginProfileGraph(devtools::ProfileInspection& inspection,
                                                         bool canRecord)
    {
        if (canRecord)
        {
            return inspection.BeginGraph();
        }
        if (inspection.Request().stage == devtools::GraphRequest::Stage::Pending)
        {
            inspection.CancelGraph();
        }
        return {};
    }

    std::optional<devtools::GraphRole>
    WindowProfile::BeginOperation(app::FrameTime start, const WindowConditions& conditions,
                                  rhi::Extent2D sceneExtent, WindowTiming& timing,
                                  bool diagnosticsPending)
    {
        m_Measurement.StartIfRequested(*m_Profile, conditions, sceneExtent, start,
                                       diagnosticsPending);
        timing.Enable(m_Profile->Enabled());
        m_Profile->Begin(timing.Start(start));
        m_RecordingGraph = BeginProfileGraph(*m_Inspection, CanRecordGraph());
        return m_RecordingGraph;
    }

    void WindowProfile::FinishAttempt(profiling::Presentation status)
    {
        if (m_Profile)
        {
            const auto handle = m_Profile->Finish(status);
            m_Measurement.Observe(handle);
            if (m_Inspection)
            {
                m_Inspection->FinishGraph(handle);
            }
        }
    }

    void WindowProfile::FinishOutput(const WindowOutput& output, const OutputSubmission* submitted,
                                     const render::ScenePublishReceipt& scene,
                                     const ImDrawData* draws)
    {
        if (!m_Profile)
        {
            return;
        }
        auto status = profiling::Presentation::NoOutput;
        if (submitted)
        {
            m_Profile->Imported(submitted->scenePoint, submitted->colorRevision);
            status = submitted->presentation ? ViewerProfile::Describe(*submitted->presentation)
                                             : profiling::Presentation::Pending;
        }
        else if (const auto skipped = output.GetAcquireStatus())
        {
            m_Profile->Skipped(*skipped);
        }
        const auto handle = m_Profile->Finish(status);
        m_Measurement.Observe(handle);
        if (!handle.key.operation)
        {
            return;
        }
        using Clock = std::chrono::steady_clock;
        const bool report = m_Diagnostics && m_RecordingGraph.has_value();
        const auto start = report ? Clock::now() : Clock::time_point{};
        output.PublishGraphs(*m_Inspection, handle, scene, m_Device.GetGraphicsQueue());
        m_Inspection->FinishGraph(handle);
        if (report)
        {
            const bool recordScene = m_RecordingGraph == devtools::GraphRole::Scene;
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
            const auto publication = m_Inspection->Preview(handle);
            const auto& retained = recordScene ? publication.scene : publication.output;
            Emit({{"event", "profile-graph"},
                  {"operation", handle.key.operation},
                  {"role", recordScene ? "scene" : "output"},
                  {"bytes", retained.requiredBytes},
                  {"publishNs", elapsed.count()},
                  {"graph", retained.plan && retained.recorded
                                ? DescribeGraph(*retained.plan, *retained.recorded)
                                : Json(nullptr)}});
        }
        if (m_DisplayMeasurement)
        {
            m_DisplayMeasurement->Observe(*m_Inspection, handle, m_Profiler, draws->TotalVtxCount,
                                          draws->TotalIdxCount);
        }
    }

    void WindowProfile::Close()
    {
        if (m_Profile)
        {
            m_Measurement.Close(*m_Profile);
            if (m_Diagnostics)
            {
                ReportHistory();
            }
        }
    }

    void WindowProfile::ReportDisplay() const
    {
        if (m_DisplayMeasurement)
        {
            m_DisplayMeasurement->Report(*m_Inspection);
        }
    }

    void WindowProfile::ReportHistory() const
    {
        const auto& inspection = *m_Inspection;
        using State = profiling::Availability;
        const auto& history = inspection.Records();
        for (size_t i = 0; i < history.Size(); ++i)
        {
            const auto view = inspection.Preview(history.At(i));
            const auto& row = *view.sample;
            const auto& host = row.host.value();
            Emit({{"event", "window-profile"},
                  {"sequence", row.sequence},
                  {"run", row.key.run},
                  {"operation", row.key.operation},
                  {"configuration", row.configuration},
                  {"scopes", row.scopeCount},
                  {"counters", row.counterCount},
                  {"hostStartNs", host.startNs},
                  {"hostIntervalNs", host.intervalNs ? Json(*host.intervalNs) : Json(nullptr)},
                  {"pollCalls", host.poll.calls},
                  {"pollNs", host.poll.nanoseconds},
                  {"profileDeliveryCalls", host.profileDelivery.calls},
                  {"profileDeliveryNs", host.profileDelivery.nanoseconds},
                  {"presentRetries", host.presentRetry.calls},
                  {"presentRetryNs", host.presentRetry.nanoseconds},
                  {"frameChecks", host.frameCheck.calls},
                  {"frameCheckNs", host.frameCheck.nanoseconds},
                  {"frameNotReady", host.frameNotReady},
                  {"eventWaits", host.eventWait.calls},
                  {"eventWaitNs", host.eventWait.nanoseconds},
                  {"scenePoint", row.sceneGraph.id.point},
                  {"sceneGraph", row.sceneGraph.id.graph},
                  {"sceneNs", row.sceneGraph.graph.nanoseconds},
                  {"sceneCollected", row.sceneGraph.collected},
                  {"worldToView", row.worldToView},
                  {"extent", {row.width, row.height}},
                  {"fov", row.verticalFovRadians},
                  {"sceneSubmission", row.sceneGraph.id.submission},
                  {"outputGraph", row.outputGraph.id.graph},
                  {"scenePassCount", row.sceneGraph.count},
                  {"outputPassCount", row.outputGraph.count},
                  {"sceneGraphRetained", view.scene.plan != nullptr},
                  {"outputGraphRetained", view.output.plan != nullptr},
                  {"sceneGraphBytes", view.scene.requiredBytes},
                  {"outputGraphBytes", view.output.requiredBytes},
                  {"outputPoint", row.outputGraph.id.point},
                  {"producerPoint", row.producerPoint},
                  {"colorRevision", row.producerColor},
                  {"sceneTimed", row.sceneGraph.state == State::Available},
                  {"outputTimed", row.outputGraph.state == State::Available},
                  {"workAvailable", row.work.state == State::Available},
                  {"workBudgetFull", row.work.state == State::BudgetFull},
                  {"pending", row.Pending()}});
        }
        Emit({{"event", "profile-settlement"},
              {"rejected", history.Rejected()},
              {"run", history.Head().run},
              {"retained", history.Size()},
              {"pending", history.Pending()},
              {"changes", history.Head().position}});
    }
}
