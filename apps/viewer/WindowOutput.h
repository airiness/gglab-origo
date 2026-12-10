#pragma once

#include <origo/devtools/ImGuiRenderer.h>
#include <origo/render/SceneSession.h>

#include <memory>

namespace origo::viewer
{
    struct OutputSubmission
    {
        uint64_t scene;
        uint64_t sceneSequence;
        rhi::SyncPoint scenePoint;
        uint64_t colorRevision;
        rhi::SyncPoint point;
        rhi::SwapchainInfo target;
        std::optional<rhi::PresentStatus> presentation;
        size_t drawCount;
        std::optional<rendergraph::GraphSnapshot> graph;
        rendergraph::GraphRunRecord run;
    };

    // Owns outstanding image credentials independently of the already published scene.
    class WindowOutput
    {
    public:
        WindowOutput(rhi::Device& device, rhi::Swapchain& swapchain)
            : m_Device(device), m_Swapchain(swapchain)
        {
        }

        void Render(render::SceneSession& session, render::SceneViewReceipt view, bool inspect,
                    devtools::ImGuiRenderer* renderer = nullptr, const ImDrawData* draws = nullptr);
        void Settle();
        [[nodiscard]] bool IsPending() const;
        [[nodiscard]] bool NeedsRebuild() const { return m_Rebuild; }
        void OnRebuilt() { m_Rebuild = false; }
        [[nodiscard]] const OutputSubmission* GetLastSubmission() const { return m_Last.get(); }
        [[nodiscard]] const auto& GetSceneSequenceWithoutOutput() const
        {
            return m_SceneSequenceWithoutOutput;
        }
        [[nodiscard]] const auto& GetAcquireStatus() const { return m_AcquireStatus; }

    private:
        void Present();
        void SettleReturn(rhi::SyncPoint point, rhi::PresentableImage image);

        rhi::Device& m_Device;
        rhi::Swapchain& m_Swapchain;
        std::optional<devtools::ImGuiBufferLease> m_Vertices;
        std::optional<render::SceneColor> m_Color;
        std::optional<rendergraph::ExecutionBatch> m_CancelBatch;
        std::optional<rhi::AcquiredImage> m_CancelImage;
        std::optional<rhi::CommandList> m_CancelList;
        std::optional<rhi::PresentableImage> m_Present;
        bool m_Returning = false;
        bool m_Rebuild = false;
        std::unique_ptr<OutputSubmission> m_Last;
        std::optional<uint64_t> m_SceneSequenceWithoutOutput;
        std::optional<rhi::AcquireStatus> m_AcquireStatus;
    };
}
