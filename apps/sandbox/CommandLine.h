#pragma once

#include "ClearCapture.h"

#include <origo/rhi/Device.h>
#include <origo/rhi/Swapchain.h>

#include <optional>
#include <string_view>
#include <variant>

namespace origo::sandbox
{
    struct ListAdaptersCommand
    {
    };

    struct InitializeOnly
    {
    };

    enum class WindowCancelPoint
    {
        Acquired,
        Recorded
    };

    enum class WindowAfterCancel
    {
        Continue,
        Rebuild,
        Close
    };

    struct WindowCancelTest
    {
        WindowCancelPoint point;
        WindowAfterCancel after;
    };

    struct WindowOptions
    {
        std::optional<rhi::AdapterUuid> requestedAdapter;
        std::optional<WindowCancelTest> cancelTest;
        rhi::WindowFaultTest faultTest = rhi::WindowFaultTest::None;
        // Presents once on two generations, rebuilding after each, before the normal loop.
        bool rebuildChainTest = false;
        rhi::PresentMode presentMode = rhi::PresentMode::Fifo;
        bool background = false;
    };

    struct OffscreenOptions
    {
        std::optional<rhi::AdapterUuid> requestedAdapter;
        std::variant<InitializeOnly, ClearPair> action;
        uint32_t readbackRowAlignment = 1;
    };

    struct CommandLineError
    {
        std::string_view message;
    };

    using CommandLineResult =
        std::variant<ListAdaptersCommand, OffscreenOptions, WindowOptions, CommandLineError>;

    [[nodiscard]] CommandLineResult ParseCommandLine(int argc, const char* const* argv);
}
