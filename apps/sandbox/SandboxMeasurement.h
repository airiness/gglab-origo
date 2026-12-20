#pragma once

#include "SandboxMenu.h"

#include <origo/devtools/MeasurementPanel.h>
#include <origo/rendergraph/GpuTimings.h>
#include <origo/rhi/Device.h>

namespace origo::sandbox
{
    // Borrows the history owned by the overlay. Only the host settles pending GPU
    // results; a cutoff freezes what was available at that boundary.
    class SandboxMeasurement
    {
    public:
        SandboxMeasurement(rhi::Device& device, profiling::History& history, size_t budgetBytes,
                           bool diagnostics)
            : m_Device(device), m_History(history), m_BudgetBytes(budgetBytes),
              m_Diagnostics(diagnostics)
        {
        }

        [[nodiscard]] bool Active() const { return m_Window && !m_Review; }
        [[nodiscard]] bool HasCommand() const { return m_Command.kind != Command::None; }
        [[nodiscard]] bool Starting() const { return m_Command.kind == Command::Start; }
        [[nodiscard]] bool Stopping() const { return m_Command.kind == Command::Stop; }
        [[nodiscard]] rendergraph::TimingMode Timing() const;

        // Return true on a recording configuration change (start or seal).
        [[nodiscard]] bool Prepare(const devtools::MeasurementLimits& limits, SandboxCase workload,
                                   rhi::Extent2D extent, bool changed);
        [[nodiscard]] bool Advance(bool changed);
        void Observe(profiling::Handle handle);
        void CancelStart();
        void Stop();
        void Draw(const devtools::MeasurementLimits& limits);

    private:
        using Command = devtools::MeasurementCommand::Kind;
        void Export();

        rhi::Device& m_Device;
        profiling::History& m_History;
        size_t m_BudgetBytes;
        bool m_Diagnostics;
        devtools::MeasurementPanel m_Panel{
            devtools::MeasurementSettings{profiling::Anchor::Independent}};
        devtools::PanelLayout m_Layout;
        devtools::MeasurementCommand m_Command;
        devtools::MeasurementSettings m_Settings;
        std::optional<profiling::MeasurementWindow> m_Window;
        std::optional<profiling::MeasurementSummary> m_Review;
        std::string m_Message;
        uint64_t m_FirstWarmup = 0, m_FirstMember = 0;
        SandboxCase m_Case{};
        rhi::Extent2D m_Extent{};
    };
}
