#pragma once

#include "DisplayMeasurement.h"
#include "ViewOptions.h"
#include "ViewerMeasurement.h"

struct ImDrawData;

namespace origo::viewer
{
    class WindowOutput;
    class WindowTiming;
    struct OutputSubmission;

    // A pending output request may survive a skipped acquire into the next operation.
    [[nodiscard]] std::optional<devtools::GraphRole>
    BeginProfileGraph(devtools::ProfileInspection& inspection, bool canRecord);

    // The host drives polling and presentation. Maintain existing measurements before
    // polling and admit a new measurement at the next operation boundary.
    class WindowProfile
    {
    public:
        WindowProfile(rhi::Device& device, render::RenderScene& scene, const ViewOptions& options,
                      const nlohmann::json& deviceInfo, const WindowConditions& conditions,
                      WindowCapture* capture = nullptr);
        [[nodiscard]] const devtools::ProfileInspection* Inspection() const noexcept
        {
            return m_Inspection ? &*m_Inspection : nullptr;
        }
        [[nodiscard]] ViewerProfile* Recorder() { return m_Profile.get(); }
        [[nodiscard]] bool Pending() const { return m_Profile && m_Profile->HasPending(); }
        void Prepare(const WindowConditions& conditions, bool workEnabled, bool changed);
        [[nodiscard]] std::optional<devtools::GraphRole>
        BeginOperation(app::FrameTime start, const WindowConditions& conditions,
                       rhi::Extent2D sceneExtent, WindowTiming& timing, bool diagnosticsPending);
        [[nodiscard]] bool Measuring() const { return m_Measurement.Active(); }
        [[nodiscard]] bool MeasurementStarting() const { return m_Measurement.Starting(); }
        [[nodiscard]] bool Collecting() const { return m_Measurement.Collecting(); }
        [[nodiscard]] std::optional<app::FrameTime> Deadline() const
        {
            return m_Measurement.Deadline();
        }
        void Advance(bool rebuild) { m_Measurement.Advance(*m_Profile, rebuild); }
        void FinishAttempt(profiling::Presentation status);
        void FinishOutput(const WindowOutput& output, const OutputSubmission* submitted,
                          const render::ScenePublishReceipt& scene, const ImDrawData* draws);
        void Close();

        // Draw the profiler and return the height available for the scene controls.
        [[nodiscard]] float Draw(uint64_t sequence, bool workEnabled, float availableHeight);
        [[nodiscard]] devtools::ProfilerPanel& Panel() { return m_Profiler; }
        [[nodiscard]] const devtools::ProfilerPanel& Panel() const { return m_Profiler; }
        [[nodiscard]] bool DisplayDone() const
        {
            return m_DisplayMeasurement && m_DisplayMeasurement->Done();
        }
        void ReportDisplay() const;

    private:
        [[nodiscard]] bool CanRecordGraph() const
        {
            return m_Profile && m_Profile->Enabled() && !Measuring();
        }
        void CreateProfile(std::string_view mode);
        void DrawRecording(bool workEnabled);
        void ApplyAction(const devtools::ProfilerAction& action);
        void ReportUi() const;
        void ReportHistory() const;

        rhi::Device& m_Device;
        render::RenderScene& m_Scene;
        WindowCapture* m_Capture;
        bool m_Diagnostics;
        bool m_FixedShot;
        bool m_Mesh;
        std::string m_PacingLabel;
        std::unique_ptr<ViewerProfile> m_Profile;
        std::optional<devtools::ProfileInspection> m_Inspection;
        std::optional<devtools::GraphRole> m_RecordingGraph;
        ViewerMeasurement m_Measurement;
        std::optional<DisplayMeasurement> m_DisplayMeasurement;
        devtools::ProfilerPanel m_Profiler;
        ViewerRecording m_DraftRecording;
        std::optional<ViewerRecording> m_PendingRecording;
        bool m_ShowMeasure = false;
        bool m_OpenMeasure = false;
    };
}
