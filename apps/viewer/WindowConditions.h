#pragma once

#include <origo/app/FramePacer.h>
#include <origo/rhi/Swapchain.h>

namespace origo::viewer
{
    // Copy the active generation with its pacing policy when a measurement starts.
    struct WindowConditions
    {
        app::FramePacerDesc pacing;
        bool vsyncRequested = true;
        rhi::SwapchainInfo surface{};

        [[nodiscard]] const char* VsyncName() const { return vsyncRequested ? "on" : "off"; }
        [[nodiscard]] rhi::PresentMode RequestedMode() const;
        [[nodiscard]] bool AcceptSurface(const rhi::SwapchainInfo& next);
    };
}
