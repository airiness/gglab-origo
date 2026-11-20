#pragma once

#include "ClearCapture.h"

#include <origo/rhi/WindowDevice.h>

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

    struct ClearRed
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
        bool background = false;
    };

    struct OffscreenOptions
    {
        std::optional<rhi::AdapterUuid> requestedAdapter;
        std::variant<InitializeOnly, ClearRed, ClearPair> action;
    };

    struct CommandLineError
    {
        std::string_view message;
    };

    using CommandLineResult =
        std::variant<ListAdaptersCommand, OffscreenOptions, WindowOptions, CommandLineError>;

    [[nodiscard]] CommandLineResult ParseCommandLine(int argc, const char* const* argv);
}
