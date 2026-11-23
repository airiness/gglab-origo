#pragma once

#include "ClearCapture.h"

#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>

#include <optional>
#include <string_view>
#include <variant>

namespace origo::sandbox
{
    struct ListAdaptersCommand
    {
        rhi::BackendKind backend = rhi::BackendKind::Vulkan;
    };

    struct InitializeOnly
    {
    };

    struct WindowOptions
    {
        rhi::BackendKind backend = rhi::BackendKind::Vulkan;
        std::optional<rhi::AdapterRequest> requestedAdapter;
        bool background = false;
    };

    struct OffscreenOptions
    {
        rhi::BackendKind backend = rhi::BackendKind::Vulkan;
        std::optional<rhi::AdapterRequest> requestedAdapter;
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
    // The spelling --backend accepts: "vulkan" or "d3d12".
    [[nodiscard]] std::string_view FormatBackend(rhi::BackendKind backend);
}
