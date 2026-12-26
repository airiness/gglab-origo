#pragma once

#include "OffscreenProfile.h"
#include "ViewerWork.h"

#include <origo/app/GraphProfile.h>
#include <origo/profiling/MeasurementWindow.h>
#include <origo/rhi/Swapchain.h>

namespace origo::viewer
{
    class WindowCapture;

    struct ViewerRecording
    {
        profiling::Sampling cpu;
        rendergraph::TimingMode gpu = rendergraph::TimingMode::Off;
        // Empty names omit the corresponding graph in Selected mode.
        profiling::PassName scene{}, output{};
        std::optional<size_t> sceneOccurrence, outputOccurrence;
    };

    // The host owns one profile per run. Only this adapter can see both native queue
    // credentials and the independent numeric records in the CPU history.
    class ViewerProfile
    {
    public:
        static constexpr size_t kWindowMembers = profiling::kDefaultMeasurementMembers;
        static constexpr size_t kDefaultBudget = app::kProfileBudgetBytes;
        // Scripted captures retain a short ring; interactive runs keep about 6 s at 165 Hz.
        static constexpr uint32_t kHistoryGroups = 32;
        static constexpr uint32_t kInteractiveGroups = 1024;
        ViewerProfile(rhi::Device& device, render::RenderScene& scene, std::string_view mode,
                      size_t members = kWindowMembers, size_t budgetBytes = kDefaultBudget,
                      uint32_t historyGroups = kHistoryGroups, WindowCapture* capture = nullptr,
                      rendergraph::ExecutionIds* offscreenIds = nullptr);
        ~ViewerProfile();
        void Select(std::string_view mode);
        void Configure(const ViewerRecording& recording);
        [[nodiscard]] const ViewerRecording& Recording() const { return m_Recording; }
        [[nodiscard]] uint64_t Version() const { return m_Version; }
        [[nodiscard]] uint64_t Step() const { return m_Step; }
        [[nodiscard]] bool Enabled() const noexcept { return m_Enabled; }
        void BeforeWindowPoll();
        void Begin(std::optional<profiling::HostTiming> host = {});
        void Submitted(const render::SceneViewReceipt& frame, const render::SceneViewDesc& view,
                       const std::optional<render::GeometryWorkRequest>& request);
        void Imported(rhi::SyncPoint producer, uint64_t color);
        [[nodiscard]] profiling::Handle
        Finish(profiling::Presentation status = profiling::Presentation::NoOutput);
        // Only called for settled outputs. A failed Present has no native status.
        void SettlePresentation(uint64_t scene, uint64_t sequence, rhi::SyncPoint point,
                                std::optional<rhi::PresentStatus> status);
        void CollectGpu();
        void Receive(const render::ScenePollResult& result);
        void Collect(const render::ScenePollResult& batch, profiling::HostSpan* delivery = nullptr);
        void Skipped(rhi::AcquireStatus status);
        void ReuseWait(uint64_t point)
        {
            if (m_Active)
            {
                m_Sample.reuseWaitPoint = point;
            }
        }
        [[nodiscard]] size_t Pending() const { return m_History.Pending(); }
        [[nodiscard]] bool HasPending() const { return Pending() || m_Timings.Pending(); }
        [[nodiscard]] profiling::History& Records() { return m_History; }
        [[nodiscard]] render::SceneExecution* Scene()
        {
            return m_Active ? m_Writer.Scene() : nullptr;
        }
        [[nodiscard]] rendergraph::ExecutionObservation* Output()
        {
            return m_Active ? m_Writer.Output() : nullptr;
        }
        [[nodiscard]] rendergraph::TimingRequest* Timing()
        {
            return m_Active && m_OutputTiming.mode != rendergraph::TimingMode::Off ? &m_OutputTiming
                                                                                   : nullptr;
        }
        [[nodiscard]] profiling::Context Cpu() const
        {
            return m_Active ? m_Writer.cpu : profiling::Context{};
        }
        [[nodiscard]] profiling::ScopeId WaitScope() const noexcept { return m_Writer.waitScope; }
        [[nodiscard]] profiling::ScopeId UiScope() const noexcept { return m_Writer.uiScope; }
        [[nodiscard]] profiling::ScopeId PollScope() const noexcept { return m_Writer.pollScope; }
        [[nodiscard]] profiling::ScopeId SceneScope() const noexcept { return m_Writer.sceneScope; }
        [[nodiscard]] profiling::ScopeId OutputScope() const noexcept
        {
            return m_Writer.outputScope;
        }
        [[nodiscard]] static profiling::Presentation Describe(rhi::PresentStatus status);

    private:
        struct Match
        {
            profiling::Handle handle;
            std::optional<render::ScenePublishReceipt> receipt;
            render::SceneViewDesc view;
            std::optional<render::GeometryWorkRequest> request;
        };
        static constexpr auto kTimingPages = profiling::Sample::kGraphs * kFrameSlots;
        // The graphs and Work may belong to different operations. Also allow an
        // outstanding presentation and the active attempt.
        static constexpr size_t kOutstanding = kTimingPages + kViewerWorkGroups + 1 + 1;
        rhi::Queue& m_Queue;
        render::RenderScene& m_Scene;
#if ORIGO_VIEWER_CAPTURE
        WindowCapture* m_Capture;
#endif
        OffscreenProfile m_Writer{"profile"};
        profiling::History m_History;
        rendergraph::GpuTimings m_Timings;
        ViewerRecording m_Recording;
        rendergraph::TimingTarget m_SceneTarget{}, m_OutputTarget{};
        rendergraph::TimingRequest m_SceneTiming;
        rendergraph::TimingRequest m_OutputTiming;
        std::array<Match, kOutstanding> m_Matches{};
        Match m_Current;
        render::SceneRasterStats m_Raster{};
        profiling::Sample m_Sample;
        std::optional<profiling::Scope> m_Root;
        uint64_t m_Step = 0, m_Version = 0;
        bool m_Active = false, m_Enabled = false;
    };
}
