#pragma once

#include <origo/rhi/Device.h>

#include "SandboxShader.h"

namespace origo::sandbox
{
    inline constexpr bool kHasDrawTriangleShaders = ORIGO_SANDBOX_HAS_TRIANGLE != 0;
    inline constexpr rhi::BindlessDesc kDrawTriangleBindings{2, 3};

    // The adapter query that admitted this session already qualified the supported capacities.
    std::optional<rhi::RhiError> CheckCaseBindings(std::string_view name,
                                                   rhi::BindlessDesc required,
                                                   rhi::BindlessDesc supported,
                                                   const std::optional<rhi::BindlessInfo>& enabled);

    std::variant<GraphicsShader, rhi::RhiError> LoadDrawTriangle(rhi::Device& device,
                                                                 rhi::BindlessDesc supported);
    std::variant<rhi::OwnedGraphicsPipeline, rhi::RhiError>
    CreateDrawTrianglePipeline(rhi::Device& device, rhi::TextureFormat colorFormat);
}
