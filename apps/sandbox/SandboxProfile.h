#pragma once

#include "SandboxMenu.h"

#include <origo/devtools/ProfileInspection.h>
#include <origo/rhi/Device.h>

namespace origo::sandbox
{
    // One overlay keeps one history across menu changes. Only Begin applies UI requests.
    class SandboxProfile
    {
    public:
        SandboxProfile(rhi::Device& device, bool diagnostics);
        ~SandboxProfile();
        [[nodiscard]] bool NeedsStartTime() const;
        void Begin(CaseColor color, rhi::Extent2D extent, bool inspect, uint64_t startNs);
        [[nodiscard]] rendergraph::RecordingOptions Options(bool output);
        void Independent(rendergraph::ExecutionBatch& batch, rhi::SyncPoint point,
                         const rendergraph::ImportSnapshot& background);
        void PrepareGraph(const rendergraph::ExecutionPlan& plan);
        // Stop the measured scope before Present. Publish only after the handoff.
        void EndCpu() noexcept;
        void Finish(devtools::GraphSource output, std::optional<rhi::AcquireStatus> skip = {});
        void FailAttempt() noexcept;
        // Only called after the image leaves the retry queue. No status means Present failed.
        void SettlePresentation(rhi::SyncPoint point, std::optional<rhi::PresentStatus> result);
        void Boundary();
        void Close();
        void Draw();
        void Toggle();
        void ToggleRecording();
        [[nodiscard]] const profiling::Sample* LastOperation() const;
        void CancelInput();
        [[nodiscard]] bool Visible() const;
        [[nodiscard]] float BottomHeight() const;
        [[nodiscard]] float CompactWidth() const;
        [[nodiscard]] bool Pending() const;
        static uint64_t NowNs();

    private:
        struct State;
        std::unique_ptr<State> m_State;
    };
}
