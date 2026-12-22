#pragma once

#include "ViewerProfile.h"

#include <origo/app/FramePacer.h>
#include <origo/devtools/MeasurementPanel.h>

#include <nlohmann/json_fwd.hpp>

namespace origo::viewer
{
    // The window host supplies completion through its normal Poll. No second GPU reader.
    class ViewerMeasurement
    {
    public:
        ViewerMeasurement(const nlohmann::json& device, const WorkOptions& work, bool courtyard,
                          bool diagnostics);

        void Prepare(ViewerProfile& profile, rhi::Queue& queue, rhi::Extent2D extent,
                     bool workEnabled, bool changed);
        void Advance(ViewerProfile& profile, bool rebuild = false);
        void Close(ViewerProfile& profile);
        void Observe(profiling::Handle handle);
        void Draw(ViewerProfile& profile, uint64_t sequence);
        [[nodiscard]] bool Active() const { return m_Window && !m_Review; }
        [[nodiscard]] bool Collecting() const
        {
            return Active() && m_Window->State() == profiling::WindowState::Collecting;
        }
        [[nodiscard]] std::optional<app::FrameTime> Deadline() const;

    private:
        [[nodiscard]] devtools::MeasurementLimits Limits(ViewerProfile& profile) const;
        void Start(ViewerProfile& profile, rhi::Extent2D extent);
        void Export();
        void Report() const;

        const nlohmann::json& m_Device;
        WorkOptions m_Work;
        bool m_Courtyard;
        bool m_Diagnostics;
        std::optional<bool> m_Gpu;
        bool m_WorkEnabled = false;
        rhi::Extent2D m_Extent{};
        devtools::MeasurementPanel m_Panel;
        devtools::PanelLayout m_Layout;
        devtools::MeasurementCommand m_Command;
        devtools::MeasurementSettings m_Settings;
        ViewerRecording m_Previous;
        std::optional<profiling::MeasurementWindow> m_Window;
        std::optional<profiling::MeasurementSummary> m_Review;
        uint64_t m_FirstWarmup = 0;
        uint64_t m_FirstMember = 0;
        uint64_t m_StartSequence = 0;
        std::string m_Message;
    };
}
