#include "CommandLine.h"

#include <bit>
#include <charconv>
#include <cmath>

namespace origo::sandbox
{
    namespace
    {
        constexpr std::string_view kUsage =
            "Usage: origo-sandbox --list-adapters | [--window [--background] "
            "| --capture-clears R G B A R G B A [--readback-row-alignment <bytes>]] "
            "[--adapter <uuid>]";
        constexpr int kCaptureChannelCount =
            static_cast<int>(ClearPair{}.size() * ClearColor{}.size());

        std::optional<rhi::AdapterUuid> ParseUuid(std::string_view text)
        {
            if (text.size() != 36)
            {
                return {};
            }
            rhi::AdapterUuid uuid{};
            size_t offset = 0;
            for (auto& byte : uuid)
            {
                if (offset == 8 || offset == 13 || offset == 18 || offset == 23)
                {
                    if (text[offset++] != '-')
                    {
                        return {};
                    }
                }
                const char* start = text.data() + offset;
                const auto [end, error] = std::from_chars(start, start + 2, byte, 16);
                if (error != std::errc{} || end != start + 2)
                {
                    return {};
                }
                offset += 2;
            }
            return uuid;
        }
    }

    CommandLineResult ParseCommandLine(int argc, const char* const* argv)
    {
        if (argc == 2 && std::string_view(argv[1]) == "--list-adapters")
        {
            return ListAdaptersCommand{};
        }

        OffscreenOptions options;
        bool window = false;
        bool background = false;
        bool rowAlignmentSet = false;
        for (int i = 1; i < argc; ++i)
        {
            const std::string_view arg = argv[i];
            const bool canSetAction =
                !window && std::holds_alternative<InitializeOnly>(options.action);
            if (arg == "--window" && canSetAction)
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
                options.requestedAdapter = ParseUuid(argv[++i]);
                if (!options.requestedAdapter)
                {
                    return CommandLineError{
                        "Invalid adapter UUID (expected 8-4-4-4-12 hexadecimal digits)."};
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
        if (window)
        {
            return WindowOptions{options.requestedAdapter, background};
        }
        if (background)
        {
            return CommandLineError{kUsage};
        }
        return options;
    }
}
