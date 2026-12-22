#pragma once

#include <origo/app/FramePacer.h>
#include <origo/rhi/Swapchain.h>

namespace origo::viewer
{
    // Copy the active generation with its pacing policy when a measurement starts.
    struct WindowConditions
    {
        app::FramePacerDesc pacing;
        rhi::SwapchainInfo surface;
    };
}
