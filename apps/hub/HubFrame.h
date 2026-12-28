#pragma once

#include <origo/app/WindowSubmission.h>
#include <origo/devtools/ImGuiRenderer.h>

namespace origo::hub
{
    // One UI frame at a time. Budget for the font, sampler and vertex stream with
    // headroom for reserved slots and retired views. This also filters adapters.
    inline constexpr rhi::BindlessDesc kUiBindings{.resourceCapacity = 128, .samplerCapacity = 4};

    struct HubFrame
    {
        rendergraph::ExecutionPlan plan;
        std::vector<rendergraph::ImportBinding> imports;
        std::vector<rendergraph::PassCallback> callbacks;
        std::optional<devtools::ImGuiDrawPass> overlay;
    };

    class HubOutput
    {
    public:
        HubOutput(rhi::Device& device, rhi::Swapchain& swapchain)
            : m_Submission(device, swapchain, "Hub")
        {
        }

        [[nodiscard]] auto Acquire() { return m_Submission.Acquire(); }
        [[nodiscard]] rhi::SyncPoint Submit(HubFrame& frame);
        std::optional<rhi::PresentStatus> Settle();
        [[nodiscard]] bool IsPending() const { return m_Submission.IsPending(); }
        [[nodiscard]] bool NeedsRebuild() const { return m_Submission.NeedsRebuild(); }
        void RequestRebuild() { m_Submission.RequestRebuild(); }
        void OnRebuilt() { m_Submission.OnRebuilt(); }

    private:
        void ReleaseSettledVertices() noexcept;

        std::optional<devtools::ImGuiBufferLease> m_Vertices;
        app::WindowSubmission m_Submission;
    };

    [[nodiscard]] HubFrame BuildFrame(const rhi::SwapchainInfo& target,
                                      devtools::ImGuiRenderer& renderer, const ImDrawData& draws);
}
