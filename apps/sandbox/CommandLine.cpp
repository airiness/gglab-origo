#include "CommandLine.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>

namespace origo::sandbox
{
    namespace
    {
        constexpr std::string_view kUsage =
            "Usage: origo-sandbox [--backend vulkan|d3d12] (--list-adapters | [--window "
            "[--background] | --capture-clears R G B A R G B A [--readback-row-alignment <bytes>]] "
            "[--adapter <uuid>|luid:<16 hexadecimal digits>])";
        constexpr int kCaptureChannelCount =
            static_cast<int>(ClearPair{}.size() * ClearColor{}.size());
        constexpr std::array kBackends{rhi::BackendKind::Vulkan, rhi::BackendKind::D3D12};
    }

    std::string_view FormatBackend(rhi::BackendKind backend)
    {
        return backend == rhi::BackendKind::D3D12 ? "d3d12" : "vulkan";
    }

    CommandLineResult ParseCommandLine(int argc, const char* const* argv)
    {
        OffscreenOptions options;
        options.backend = ORIGO_RHI_HAS_VULKAN ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
        bool list = false;
        bool window = false;
        bool background = false;
        bool rowAlignmentSet = false;
        bool backendSet = false;
        for (int i = 1; i < argc; ++i)
        {
            const std::string_view arg = argv[i];
            const bool canSetAction =
                !list && !window && std::holds_alternative<InitializeOnly>(options.action);
            if (arg == "--list-adapters" && canSetAction)
            {
                list = true;
            }
            else if (arg == "--backend" && !backendSet && i + 1 < argc)
            {
                const std::string_view name = argv[++i];
                const auto backend = std::ranges::find(kBackends, name, FormatBackend);
                if (backend == kBackends.end())
                {
                    return CommandLineError{"Expected --backend vulkan or --backend d3d12."};
                }
                options.backend = *backend;
                backendSet = true;
            }
            else if (arg == "--window" && canSetAction)
            {
                window = true;
            }
            else if (arg == "--capture-clears" && canSetAction && argc - i > kCaptureChannelCount)
            {
                ClearPair colors{};
                for (auto& color : colors)
                {
                    for (auto& channel : color)
                    {
                        const std::string_view text = argv[++i];
                        const char* end = text.data() + text.size();
                        const auto parsed = std::from_chars(text.data(), end, channel);
                        if (parsed.ec != std::errc{} || parsed.ptr != end ||
                            !std::isfinite(channel) || channel < 0.0f || channel > 1.0f)
                        {
                            return CommandLineError{"Expected a clear channel in [0, 1]."};
                        }
                    }
                }
                options.action = colors;
            }
            else if (arg == "--readback-row-alignment" && !rowAlignmentSet && i + 1 < argc)
            {
                const std::string_view text = argv[++i];
                const char* end = text.data() + text.size();
                const auto parsed = std::from_chars(text.data(), end, options.readbackRowAlignment);
                if (parsed.ec != std::errc{} || parsed.ptr != end ||
                    !std::has_single_bit(options.readbackRowAlignment))
                {
                    return CommandLineError{"Expected a nonzero power-of-two row alignment."};
                }
                rowAlignmentSet = true;
            }
            else if (arg == "--background" && !background)
            {
                background = true;
            }
            else if (arg == "--adapter" && !options.requestedAdapter && i + 1 < argc)
            {
                options.requestedAdapter = rhi::ParseAdapterRequest(argv[++i]);
                if (!options.requestedAdapter)
                {
                    return CommandLineError{"Invalid adapter (expected a UUID in 8-4-4-4-12 "
                                            "hexadecimal digits, or luid: and 16 hexadecimal "
                                            "digits)."};
                }
            }
            else
            {
                return CommandLineError{kUsage};
            }
        }
        if (rowAlignmentSet && !std::holds_alternative<ClearPair>(options.action))
        {
            return CommandLineError{kUsage};
        }
        if (list)
        {
            if (background || options.requestedAdapter)
            {
                return CommandLineError{kUsage};
            }
            return ListAdaptersCommand{options.backend};
        }
        if (window)
        {
            return WindowOptions{options.backend, options.requestedAdapter, background};
        }
        if (background)
        {
            return CommandLineError{kUsage};
        }
        return options;
    }
}
