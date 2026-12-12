#pragma once

#include <origo/devtools/ImGuiRenderer.h>

namespace origo::hub
{
    inline constexpr rhi::BindlessDesc kUiBindings{128, 4};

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
