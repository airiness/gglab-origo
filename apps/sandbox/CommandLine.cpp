#include "CommandLine.h"

#include <bit>
#include <charconv>
#include <cmath>
#include <utility>

namespace origo::sandbox
{
    namespace
    {
        constexpr std::string_view kUsage =
            "Usage: origo-sandbox --list-adapters | [--window [--background] [--test-cancel "
            "acquire|record "
            "continue|rebuild|close | --test-fault submit-not-enqueued|cleanup-not-enqueued|"
            "cleanup-exhausted|present-not-enqueued|cleanup-present-not-enqueued|wait-timeout|"
            "wait-exhausted|device-lost|shutdown-wait-timeout|shutdown-device-lost | "
            "--test-rebuild-chain fifo|mailbox] "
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

        std::optional<WindowCancelTest> ParseCancelTest(std::string_view point,
                                                        std::string_view after)
        {
            if (point != "acquire" && point != "record")
            {
                return {};
            }
            const auto when =
                point == "acquire" ? WindowCancelPoint::Acquired : WindowCancelPoint::Recorded;
            if (after == "continue")
            {
                return WindowCancelTest{when, WindowAfterCancel::Continue};
            }
            if (after == "rebuild")
            {
                return WindowCancelTest{when, WindowAfterCancel::Rebuild};
            }
            if (after == "close")
            {
                return WindowCancelTest{when, WindowAfterCancel::Close};
            }
            return {};
        }

        rhi::WindowFaultTest ParseFaultTest(std::string_view text)
        {
            using Test = rhi::WindowFaultTest;
            constexpr std::pair<std::string_view, Test> cases[] = {
                {"submit-not-enqueued", Test::SubmitNotEnqueued},
                {"cleanup-not-enqueued", Test::CleanupNotEnqueued},
                {"cleanup-exhausted", Test::CleanupExhausted},
                {"present-not-enqueued", Test::PresentNotEnqueued},
                {"cleanup-present-not-enqueued", Test::CleanupPresentNotEnqueued},
                {"wait-timeout", Test::WaitTimeout},
                {"wait-exhausted", Test::WaitExhausted},
                {"device-lost", Test::DeviceLost},
                {"shutdown-wait-timeout", Test::ShutdownWaitTimeout},
                {"shutdown-device-lost", Test::ShutdownDeviceLost}};
            for (const auto& [name, test] : cases)
            {
                if (text == name)
                {
                    return test;
                }
            }
            return Test::None;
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
        std::optional<WindowCancelTest> cancelTest;
        auto faultTest = rhi::WindowFaultTest::None;
        std::optional<rhi::PresentMode> rebuildChain;
        for (int i = 1; i < argc; ++i)
        {
            const std::string_view arg = argv[i];
            const bool canSetAction =
                !window && std::holds_alternative<InitializeOnly>(options.action);
            const bool canSetTest =
                !cancelTest && faultTest == rhi::WindowFaultTest::None && !rebuildChain;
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
            else if (arg == "--test-cancel" && canSetTest && argc - i > 2)
            {
                cancelTest = ParseCancelTest(argv[i + 1], argv[i + 2]);
                if (!cancelTest)
                {
                    return CommandLineError{kUsage};
                }
                i += 2;
            }
            else if (arg == "--test-fault" && canSetTest && i + 1 < argc)
            {
                faultTest = ParseFaultTest(argv[++i]);
                if (faultTest == rhi::WindowFaultTest::None)
                {
                    return CommandLineError{kUsage};
                }
            }
            else if (arg == "--test-rebuild-chain" && canSetTest && i + 1 < argc)
            {
                const std::string_view mode = argv[++i];
                if (mode != "fifo" && mode != "mailbox")
                {
                    return CommandLineError{kUsage};
                }
                rebuildChain =
                    mode == "mailbox" ? rhi::PresentMode::Mailbox : rhi::PresentMode::Fifo;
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
            return WindowOptions{options.requestedAdapter,
                                 cancelTest,
                                 faultTest,
                                 rebuildChain.has_value(),
                                 rebuildChain.value_or(rhi::PresentMode::Fifo),
                                 background};
        }
        if (background || cancelTest || faultTest != rhi::WindowFaultTest::None || rebuildChain)
        {
            return CommandLineError{kUsage};
        }
        return options;
    }
}
