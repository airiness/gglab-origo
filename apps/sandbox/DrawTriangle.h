#pragma once

#include <origo/rhi/Device.h>

namespace origo::sandbox
{
    inline constexpr bool kHasDrawTriangleShaders = ORIGO_SANDBOX_HAS_TRIANGLE != 0;
    inline constexpr rhi::BindlessDesc kDrawTriangleBindings{2, 3};

    std::variant<rhi::OwnedGraphicsPipeline, rhi::RhiError>
    CreateDrawTrianglePipeline(rhi::Device& device, rhi::TextureFormat colorFormat);
}
