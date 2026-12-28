#pragma once

#include <origo/rhi/Device.h>

namespace consumer
{
    // This draw only needs a small heap including the reserved slots.
    inline constexpr origo::rhi::BindlessDesc kBindings{2, 3};

    origo::rhi::OwnedGraphicsPipeline LoadTriangle(origo::rhi::Device& device);
}
