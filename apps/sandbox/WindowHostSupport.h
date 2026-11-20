#pragma once

#include "ClearCapture.h"

#include <origo/rhi/WindowDevice.h>

#include <cstdint>
#include <variant>

namespace origo::sandbox
{
    // Shared by the normal window loop and the scripted window tests.
    inline constexpr ClearColor kRed{1.0f, 0.0f, 0.0f, 1.0f};
    inline constexpr ClearColor kCyan{0.0f, 1.0f, 1.0f, 1.0f};

    bool PumpMessages();
    ExitCode PrintWindowError(const rhi::RhiError& error);
    void PrintSwapchain(rhi::SwapchainInfo info);
    void PrintAcquired(rhi::AcquiredWindowImage image);

    std::variant<rhi::WindowFrame, rhi::RhiError> CancelAndReport(rhi::WindowDevice& device,
                                                                  rhi::AcquiredWindowImage image);
    std::variant<uint64_t, rhi::RhiError> RecordOrCancel(rhi::WindowDevice& device,
                                                         rhi::AcquiredWindowImage image,
                                                         const ClearColor& color);
}
