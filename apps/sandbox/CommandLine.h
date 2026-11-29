#pragma once

#include "ClearCapture.h"

#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>

#include <iosfwd>
#include <optional>
#include <string_view>
#include <variant>

namespace origo::sandbox
{
    struct HelpCommand
    {
    };

    struct ListAdaptersCommand
    {
        rhi::BackendKind backend = rhi::BackendKind::Vulkan;
    };

    struct WindowOptions
    {
        rhi::BackendKind backend = rhi::BackendKind::Vulkan;
        std::optional<rhi::AdapterRequest> requestedAdapter;
        bool background = false;
        bool drawTriangle = false;
        bool graphOverlay = false;
    };

    struct CaptureOptions
    {
        rhi::BackendKind backend = rhi::BackendKind::Vulkan;
        std::optional<rhi::AdapterRequest> requestedAdapter;
        ClearPair colors{};
        uint32_t readbackRowAlignment = 1;
        bool drawTriangle = false;
        CaptureExecution execution = CaptureExecution::Manual;
    };

    struct CommandLineError
    {
        std::string_view message;
    };

    struct OverlayCheckOptions
    {
        rhi::BackendKind backend;
        std::optional<rhi::AdapterRequest> requestedAdapter;
    };

    using CommandLineResult = std::variant<HelpCommand, ListAdaptersCommand, CaptureOptions,
                                           WindowOptions, OverlayCheckOptions, CommandLineError>;

    [[nodiscard]] CommandLineResult ParseCommandLine(int argc, const char* const* argv);
    void PrintCommandLineHelp(std::ostream& output);
    // The spelling --backend accepts: "vulkan" or "d3d12".
    [[nodiscard]] std::string_view FormatBackend(rhi::BackendKind backend);
}
