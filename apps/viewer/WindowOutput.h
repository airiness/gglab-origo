#pragma once

#include <origo/app/WindowSubmission.h>
#include <origo/devtools/ImGuiRenderer.h>
#include <origo/render/SceneSession.h>
#ifndef ORIGO_VIEWER_PROFILING
#error "Use the Viewer runtime profiling definitions when including private Viewer headers."
#endif
#if ORIGO_VIEWER_PROFILING
#include <origo/devtools/ProfileInspection.h>
#endif

#include <functional>
#include <memory>

namespace origo::viewer
{
    struct WorkOutput;
    class WindowCapture;
#if ORIGO_VIEWER_PROFILING
    class ViewerProfile;
#endif

    struct OutputSubmission
    {
        uint64_t scene;
        uint64_t revision;
        uint64_t sceneSequence;
        rhi::SyncPoint scenePoint;
        uint64_t colorRevision;
        rhi::SyncPoint point;
        rhi::SwapchainInfo target;
        std::optional<rhi::PresentStatus> presentation;
        size_t drawCount;
        std::optional<rendergraph::GraphSnapshot> graph;
        rendergraph::GraphRunRecord run;
        bool presentationFailed = false;
        rhi::Extent2D sceneExtent{};
#if ORIGO_VIEWER_PROFILING
        void ReportPresentation(ViewerProfile& profile) const;
#endif
    };

    // Owns outstanding image credentials independently of the already published scene.
    class WindowOutput
    {
    public:
        // One notification per settled business output, including a failed Present.
        using Report = std::function<void(const OutputSubmission&)>;
        WindowOutput(rhi::Device& device, rhi::Swapchain& swapchain, Report report = {})
            : m_Swapchain(swapchain), m_Submission(device, swapchain, "Viewer"),
              m_Report(std::move(report))
        {
        }

        void Render(render::SceneSession& session, render::SceneViewReceipt view, bool inspect,
                    devtools::ImGuiRenderer* renderer = nullptr, const ImDrawData* draws = nullptr,
                    WorkOutput* work = nullptr,
                    rendergraph::ExecutionObservation* execution = nullptr,
                    rendergraph::TimingRequest* timing = nullptr,
                    std::optional<rhi::Extent2D> fitSource = {});
        void Settle();
#if ORIGO_VIEWER_CAPTURE
        void SetCapture(WindowCapture* capture) { m_Capture = capture; }
        // Alias the immutable CPU graph and run using the pre-enqueue owner.
        [[nodiscard]] std::shared_ptr<const OutputSubmission> ShareGraph() const noexcept
        {
            return m_Last && m_Last->graph ? m_Last : nullptr;
        }
#endif
#if ORIGO_VIEWER_PROFILING
        void PublishGraphs(devtools::ProfileInspection& inspection, profiling::Handle handle,
                           const render::ScenePublishReceipt& scene,
                           const rhi::Queue& queue) const noexcept;
#endif
        [[nodiscard]] bool IsPending() const { return m_Submission.IsPending(); }
        [[nodiscard]] bool NeedsRebuild() const { return m_Submission.NeedsRebuild(); }
        void RequestRebuild() { m_Submission.RequestRebuild(); }
        void OnRebuilt() { m_Submission.OnRebuilt(); }
        [[nodiscard]] const OutputSubmission* GetLastSubmission() const { return m_Last.get(); }
        [[nodiscard]] const auto& GetSceneSequenceWithoutOutput() const
        {
            return m_SceneSequenceWithoutOutput;
        }
        [[nodiscard]] const auto& GetAcquireStatus() const { return m_AcquireStatus; }

    private:
        void ReleaseSettledInputs() noexcept;

        rhi::Swapchain& m_Swapchain;
        std::optional<render::SceneColor> m_Color;
        std::optional<devtools::ImGuiBufferLease> m_Vertices;
        app::WindowSubmission m_Submission;
        Report m_Report;
#if ORIGO_VIEWER_CAPTURE
        WindowCapture* m_Capture = nullptr;
#endif
        std::shared_ptr<OutputSubmission> m_Last;
        std::optional<uint64_t> m_SceneSequenceWithoutOutput;
        std::optional<rhi::AcquireStatus> m_AcquireStatus;
    };
}
