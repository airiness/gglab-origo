#pragma once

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

    [[nodiscard]] HubFrame BuildFrame(const rhi::SwapchainInfo& target,
                                      devtools::ImGuiRenderer& renderer, const ImDrawData& draws);
}
