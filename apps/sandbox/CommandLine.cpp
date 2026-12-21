#include "CommandLine.h"
#include "DrawTriangle.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <ostream>

namespace origo::sandbox
{
    namespace
    {
        constexpr std::string_view kUsage =
            "Usage:\n"
            "  origo-sandbox [--background] [--backend <backend>] [--adapter <id>]\n"
            "  origo-sandbox --list-adapters [--backend <backend>]\n"
            "  origo-sandbox --capture-clears R G B A R G B A [--readback-row-alignment <bytes>]\n"
            "                [--backend <backend>] [--adapter <id>]\n"
            "  origo-sandbox --help";
        constexpr int kCaptureChannelCount =
            static_cast<int>(ClearPair{}.size() * ClearColor{}.size());
        constexpr std::array kBackends{rhi::BackendKind::Vulkan, rhi::BackendKind::D3D12};
        constexpr rhi::BackendKind kDefaultBackend =
            ORIGO_RHI_HAS_VULKAN ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;

        enum class Action
        {
            ListAdapters,
            Capture,
            WindowTriangle,
            CaptureTriangle,
            WindowOverlay
        };

        std::string_view GetTriangleBackendError(rhi::BackendKind backend)
        {
            if (backend == rhi::BackendKind::Vulkan)
            {
                if (!ORIGO_RHI_HAS_VULKAN)
                {
                    return "This build has no Vulkan backend for DrawTriangle.";
                }
                if (!ORIGO_SANDBOX_HAS_TRIANGLE_SPIRV)
                {
                    return "DrawTriangle on Vulkan requires the spirv_1_6 shader profile. "
                           "Include it in ORIGO_SHADER_PROFILES and rebuild.";
                }
            }
            else
            {
                if (!ORIGO_RHI_HAS_D3D12)
                {
                    return "This build has no D3D12 backend for DrawTriangle.";
                }
                if (!ORIGO_SANDBOX_HAS_TRIANGLE_DXIL)
                {
                    return "DrawTriangle on D3D12 requires the sm_6_6 shader profile. "
                           "Include it in ORIGO_SHADER_PROFILES and rebuild.";
                }
            }
            return {};
        }
    }

    std::string_view FormatBackend(rhi::BackendKind backend)
    {
        return backend == rhi::BackendKind::D3D12 ? "d3d12" : "vulkan";
    }

    void PrintCommandLineHelp(std::ostream& output)
    {
        const auto defaultBackend = FormatBackend(kDefaultBackend);
        const auto availableBackends = ORIGO_RHI_HAS_VULKAN && ORIGO_RHI_HAS_D3D12
                                           ? std::string_view{"vulkan, d3d12"}
                                           : defaultBackend;
        output
            << kUsage
            << "\n\nThe default action opens a clear-color window (Windows only).\n\n"
               "Options:\n"
               "  -h, --help                 Show this help and exit.\n"
               "  --list-adapters            List adapters and capabilities.\n"
               "  --background               Open the window without activating it.\n"
               "  --capture-clears           Read back two clears with RGBA channels in [0, 1].\n"
               "  --readback-row-alignment   Request power-of-two row alignment for captures.\n"
               "  --backend <backend>        Select a graphics backend.\n"
               "  --adapter <id>             Select a Vulkan UUID or a luid:<16 hex digits>.\n";
        if (kHasDrawTriangleShaders)
        {
            output << "  --draw-triangle            Draw the shader sample in a window.\n"
                      "  --capture-triangle         Draw the shader sample and read back the "
                      "target.\n";
        }
#if ORIGO_SANDBOX_HAS_RENDERGRAPH
        output
            << "  --execution <manual|graph> Choose the offscreen triangle execution path.\n"
               "  --gpu-timing <graph|draw|all>  Time the graph and optionally its pass bodies.\n";
#endif
#if ORIGO_SANDBOX_HAS_OVERLAY
        output << "  --graph-overlay            Open the RenderGraph debug overlay in a window.\n";
#if ORIGO_SANDBOX_PROFILING
        output << "  --profile-diagnostics      Log profiler events for --graph-overlay.\n";
#endif
#endif
        output << "\nBackends in this build: " << availableBackends
               << " (default: " << defaultBackend << ")\n";
        if (kHasDrawTriangleShaders)
        {
            output << "DrawTriangle backends in this build:";
            bool listed = false;
            for (const auto backend : kBackends)
            {
                if (GetTriangleBackendError(backend).empty())
                {
                    output << (listed ? ", " : " ") << FormatBackend(backend);
                    listed = true;
                }
            }
            output << (listed ? "\n" : " none\n");
        }
    }

    CommandLineResult ParseCommandLine(int argc, const char* const* argv)
    {
        if (argc == 2 &&
            (std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-h"))
        {
            return HelpCommand{};
        }
        auto backend = kDefaultBackend;
        std::optional<rhi::AdapterRequest> requestedAdapter;
        std::optional<Action> action;
        ClearPair colors{};
        uint32_t readbackRowAlignment = 1;
        bool background = false;
        bool profileDiagnostics = false;
        bool rowAlignmentSet = false;
        bool backendSet = false;
        std::optional<CaptureExecution> execution;
        TriangleTiming timing = TriangleTiming::Off;
        for (int i = 1; i < argc; ++i)
        {
            const std::string_view arg = argv[i];
            if (arg == "--list-adapters" && !action)
            {
                action = Action::ListAdapters;
            }
            else if (arg == "--backend" && !backendSet && i + 1 < argc)
            {
                const std::string_view name = argv[++i];
                const auto found = std::ranges::find(kBackends, name, FormatBackend);
                if (found == kBackends.end())
                {
                    return CommandLineError{"Expected --backend vulkan or --backend d3d12."};
                }
                backend = *found;
                backendSet = true;
            }
            else if (kHasDrawTriangleShaders && arg == "--draw-triangle" && !action)
            {
                action = Action::WindowTriangle;
            }
            else if (kHasDrawTriangleShaders && arg == "--capture-triangle" && !action)
            {
                action = Action::CaptureTriangle;
            }
#if ORIGO_SANDBOX_HAS_OVERLAY
            else if (arg == "--graph-overlay" && !action)
            {
                action = Action::WindowOverlay;
            }
#if ORIGO_SANDBOX_PROFILING
            else if (arg == "--profile-diagnostics" && !profileDiagnostics)
            {
                profileDiagnostics = true;
            }
#endif
#endif
#if ORIGO_SANDBOX_HAS_RENDERGRAPH
            else if (arg == "--gpu-timing" && timing == TriangleTiming::Off && i + 1 < argc)
            {
                const std::string_view value = argv[++i];
                if (value == "graph")
                {
                    timing = TriangleTiming::Graph;
                }
                else if (value == "draw")
                {
                    timing = TriangleTiming::Draw;
                }
                else if (value == "all")
                {
                    timing = TriangleTiming::All;
                }
                else
                {
                    return CommandLineError{"Expected --gpu-timing graph, draw or all."};
                }
            }
#endif
            else if (arg == "--execution" && !execution && i + 1 < argc)
            {
                const std::string_view value = argv[++i];
                if (value == "manual")
                {
                    execution = CaptureExecution::Manual;
                }
#if ORIGO_SANDBOX_HAS_RENDERGRAPH
                else if (value == "graph")
                {
                    execution = CaptureExecution::Graph;
                }
#endif
                else
                {
                    return CommandLineError{"Requested execution path is unavailable."};
                }
            }
            else if (arg == "--capture-clears" && !action && argc - i > kCaptureChannelCount)
            {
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
                action = Action::Capture;
            }
            else if (arg == "--readback-row-alignment" && !rowAlignmentSet && i + 1 < argc)
            {
                const std::string_view text = argv[++i];
                const char* end = text.data() + text.size();
                const auto parsed = std::from_chars(text.data(), end, readbackRowAlignment);
                if (parsed.ec != std::errc{} || parsed.ptr != end ||
                    !std::has_single_bit(readbackRowAlignment))
                {
                    return CommandLineError{"Expected a nonzero power-of-two row alignment."};
                }
                rowAlignmentSet = true;
            }
            else if (arg == "--background" && !background)
            {
                background = true;
            }
            else if (arg == "--adapter" && !requestedAdapter && i + 1 < argc)
            {
                requestedAdapter = rhi::ParseAdapterRequest(argv[++i]);
                if (!requestedAdapter)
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
        if (profileDiagnostics && action != Action::WindowOverlay)
        {
            return CommandLineError{"--profile-diagnostics requires --graph-overlay."};
        }
        if (action == Action::WindowTriangle || action == Action::CaptureTriangle)
        {
            if (const auto error = GetTriangleBackendError(backend); !error.empty())
            {
                return CommandLineError{error};
            }
        }
        if (timing != TriangleTiming::Off && execution != CaptureExecution::Graph)
        {
            return CommandLineError{"--gpu-timing requires --execution graph."};
        }
        if (execution && action != Action::CaptureTriangle)
        {
            return CommandLineError{"--execution applies to --capture-triangle."};
        }
        if (action == Action::Capture || action == Action::CaptureTriangle)
        {
            if (background)
            {
                return CommandLineError{kUsage};
            }
            return CaptureOptions{backend,
                                  requestedAdapter,
                                  colors,
                                  readbackRowAlignment,
                                  action == Action::CaptureTriangle,
                                  execution.value_or(CaptureExecution::Manual),
                                  timing};
        }
        if (rowAlignmentSet)
        {
            return CommandLineError{kUsage};
        }
        if (action == Action::ListAdapters)
        {
            if (background || requestedAdapter)
            {
                return CommandLineError{kUsage};
            }
            return ListAdaptersCommand{backend};
        }
        return WindowOptions{backend,
                             requestedAdapter,
                             background,
                             action == Action::WindowTriangle,
                             action == Action::WindowOverlay,
                             profileDiagnostics};
    }
}
