#pragma once

#include "ClearCapture.h"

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

    struct WindowOptions
    {
        std::optional<rhi::AdapterUuid> requestedAdapter;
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
