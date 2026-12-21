#pragma once

#include <origo/devtools/ImGuiRenderer.h>

#include <string>

namespace origo::app
{
    // One outstanding swapchain transaction. The host builds its own graph and decides
    // when to acquire, submit, settle, rebuild and stop. It must settle before destruction.
    class WindowSubmission
    {
    public:
        WindowSubmission(rhi::Device& device, rhi::Swapchain& swapchain, std::string_view owner)
            : m_Device(device), m_Swapchain(swapchain), m_Owner(owner)
        {
        }

        // No status means the image is held here for Submit or cancellation via Settle.
        [[nodiscard]] std::optional<rhi::AcquireStatus> Acquire();
        [[nodiscard]] rhi::SyncPoint
        Submit(const rendergraph::ExecutionPlan& plan,
               std::span<const rendergraph::ImportBinding> imports,
               std::span<const rendergraph::PassCallback> callbacks,
               std::optional<devtools::ImGuiDrawPass> overlay,
               rendergraph::GraphRunRecord* run = nullptr,
               rendergraph::SynchronizationPlan* synchronization = nullptr,
               rendergraph::ExecutionObservation* execution = nullptr,
               rendergraph::TimingRequest* timing = nullptr);
        // Retry while pending. Only a submitted frame produces a presentation status.
        std::optional<rhi::PresentStatus> Settle();
        [[nodiscard]] bool IsPending() const;
        // Resize or restore overrides the retry limit. A deferred rebuild consumes no retry.
        void RequestRebuild() { m_Rebuild = Rebuild::Required; }
        [[nodiscard]] bool NeedsRebuild() const;
        void OnRebuilt();

    private:
        std::optional<rhi::PresentStatus> Present();
        void SettleReturn(rhi::SyncPoint point, rhi::PresentableImage image);

        rhi::Device& m_Device;
        rhi::Swapchain& m_Swapchain;
        std::string m_Owner;
        std::optional<devtools::ImGuiBufferLease> m_Vertices;
        std::optional<rendergraph::ExecutionBatch> m_CancelBatch;
        std::optional<rhi::AcquiredImage> m_CancelImage;
        std::optional<rhi::CommandList> m_CancelList;
        std::optional<rhi::PresentableImage> m_Present;
        bool m_Returning = false;
        enum class Rebuild
        {
            None,
            Suboptimal,
            Retried,
            Required
        };
        Rebuild m_Rebuild = Rebuild::None;
    };
}
