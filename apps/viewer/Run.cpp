#include <origo/viewer/Run.h>

#include "OffscreenCheck.h"
#include "SceneShaders.h"
#include "ViewerError.h"
#include "WindowHost.h"

#include <origo/core/Require.h>
#include <origo/platform/ExecutableDirectory.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/RhiError.h>

#include <charconv>
#include <cmath>
#include <iostream>
#include <string_view>

#include <nlohmann/json.hpp>

namespace origo::viewer
{
    namespace
    {
        using Json = nlohmann::json;
        // Adapter-selection budget for scene tables, geometry, in-flight views, composite
        // and overlay, including reserved slots. This is headroom for the reference scenes.
        constexpr rhi::BindlessDesc kSceneBindings{.resourceCapacity = 256, .samplerCapacity = 8};
        constexpr int kNoAdapter = 77;

        enum class Action
        {
            Offscreen,
            World,
            Capture,
            ListAdapters,
            Help
        };

        struct Options
        {
            rhi::BackendKind backend =
                ORIGO_RHI_HAS_VULKAN ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
            std::optional<Action> action;
            std::optional<rhi::AdapterRequest> adapter;
            WindowOptions window;
            std::filesystem::path captureImage;
        };

        Options Parse(int argc, const char* const* argv)
        {
            Options options;
            bool courtyardRequested = false;
            for (int i = 1; i < argc; ++i)
            {
                const std::string_view arg = argv[i];
                if (arg == "--backend")
                {
                    core::Require(++i < argc, "expected --backend vulkan|d3d12");
                    const std::string_view name = argv[i];
                    core::Require(name == "vulkan" || name == "d3d12", "unknown backend");
                    options.backend =
                        name == "vulkan" ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
                }
                else if (arg == "--adapter")
                {
                    core::Require(++i < argc, "expected an adapter UUID or luid:<hex>");
                    options.adapter = rhi::ParseAdapterRequest(argv[i]);
                    core::Require(options.adapter.has_value(), "invalid adapter UUID or LUID");
                }
                else if (arg == "--offscreen-check" || arg == "--world-check" ||
                         arg == "--list-adapters" || arg == "--help")
                {
                    core::Require(!options.action, "select only one Viewer action");
                    options.action = arg == "--offscreen-check" ? Action::Offscreen
                                     : arg == "--world-check"   ? Action::World
                                     : arg == "--list-adapters" ? Action::ListAdapters
                                                                : Action::Help;
                }
                else if (arg == "--window-diagnostics")
                {
                    options.window.diagnostics = true;
                }
                else if (arg == "--geometry-work")
                {
                    core::Require(!options.window.geometryWork && ++i < argc,
                                  "expected one --geometry-work auto|<capacity>");
                    auto& request = options.window.geometryWork.emplace();
                    const std::string_view text = argv[i];
                    if (text != "auto")
                    {
                        const auto* end = text.data() + text.size();
                        const auto parsed =
                            std::from_chars(text.data(), end, request.capacity.emplace());
                        core::Require(parsed.ec == std::errc{} && parsed.ptr == end,
                                      "expected auto or an unsigned geometry work capacity");
                    }
                }
                else if (arg == "--courtyard")
                {
                    courtyardRequested = true;
                }
                else if (arg == "--raster-fixture")
                {
                    options.window.courtyard = false;
                }
                else if (arg == "--courtyard-shot")
                {
                    core::Require(!options.window.shot && ++i < argc,
                                  "expected one --courtyard-shot overview|reverse|reverse-edited");
                    const std::string_view name = argv[i];
                    for (const auto shot : {CourtyardShot::Overview, CourtyardShot::Reverse,
                                            CourtyardShot::ReverseEdited})
                    {
                        if (name == GetShotName(shot))
                        {
                            options.window.shot = shot;
                            break;
                        }
                    }
                    core::Require(options.window.shot.has_value(), "unknown courtyard shot");
                }
                else if (arg == "--capture-offscreen")
                {
                    core::Require(!options.action && ++i < argc,
                                  "expected --capture-offscreen <image.ppm>");
                    options.action = Action::Capture;
                    options.captureImage = argv[i];
                    core::Require(options.captureImage.extension() == ".ppm",
                                  "capture image must end in .ppm");
                }
                else if (arg == "--animation-time")
                {
                    core::Require(!options.window.animationTime && ++i < argc,
                                  "expected one --animation-time <seconds>");
                    const std::string_view text = argv[i];
                    const auto* end = text.data() + text.size();
                    double seconds = 0;
                    const auto parsed = std::from_chars(text.data(), end, seconds);
                    core::Require(parsed.ec == std::errc{} && parsed.ptr == end &&
                                      std::isfinite(seconds) && seconds >= 0,
                                  "--animation-time requires finite, nonnegative seconds");
                    options.window.animationTime = seconds;
                }
                else
                {
                    throw std::runtime_error(std::format("unknown option {}", arg));
                }
            }
            core::Require(!options.adapter || !options.action ||
                              options.action == Action::Offscreen ||
                              options.action == Action::World || options.action == Action::Capture,
                          "--adapter requires a window or an offscreen run");
            core::Require(!options.window.diagnostics || !options.action,
                          "--window-diagnostics requires a window");
            core::Require(!options.window.geometryWork || !options.action ||
                              options.action == Action::Capture,
                          "--geometry-work requires a window or --capture-offscreen");
            core::Require(options.action != Action::Capture || options.window.shot,
                          "--capture-offscreen requires --courtyard-shot");
            core::Require(options.window.courtyard ||
                              (!options.action && !courtyardRequested && !options.window.shot),
                          "--raster-fixture requires a window and cannot be combined with "
                          "--courtyard or --courtyard-shot");
            core::Require((!courtyardRequested && !options.window.shot) || !options.action ||
                              options.action == Action::Capture,
                          "the courtyard requires a window or --capture-offscreen");
            core::Require(!options.window.animationTime ||
                              (!options.action && options.window.courtyard && !options.window.shot),
                          "--animation-time requires an interactive courtyard");
            return options;
        }

        Json DescribeAdapter(const rhi::AdapterInfo& adapter)
        {
            Json result{{"name", adapter.name}};
            if (adapter.deviceUuid)
            {
                result["uuid"] = rhi::FormatAdapterUuid(*adapter.deviceUuid);
            }
            if (adapter.deviceLuid)
            {
                result["luid"] = "luid:" + rhi::FormatAdapterLuid(*adapter.deviceLuid);
            }
            if (adapter.driver)
            {
                result["driver"] = {{"name", adapter.driver->name}, {"info", adapter.driver->info}};
            }
            for (const auto& detail : adapter.backendDetails)
            {
                result["details"][detail.key] = detail.value;
            }
            return result;
        }

        int Execute(const Options& options, std::optional<app::Window>& window,
                    app::RunResult& result)
        {
            if (options.action == Action::Help)
            {
                std::cout
                    << "Usage: origo-viewer [--offscreen-check|--world-check] "
                       "[--backend vulkan|d3d12] "
                       "[--adapter <uuid|luid:hex>]\n"
                       "       origo-viewer --list-adapters [--backend vulkan|d3d12]\n"
                       "       --courtyard opens the First World sculpture courtyard (default)\n"
                       "       --raster-fixture opens the two-instance raster fixture\n"
                       "       --animation-time <seconds> opens the courtyard paused at a "
                       "fixed pose\n"
                       "       --courtyard-shot overview|reverse|reverse-edited opens a fixed, "
                       "overlay-free view\n"
                       "       --capture-offscreen <image.ppm> captures that shot without a "
                       "window\n"
                       "       --geometry-work auto|<capacity> requests scene statistics\n"
                       "       --window-diagnostics logs window controls and submissions\n";
                return 0;
            }
            if (!options.action)
            {
                result.stage = "window";
                window.emplace(DescribeViewerWindow(options.window));
            }
            result.stage = "instance";
            auto instance = Take(rhi::Instance::Create({options.backend, window.has_value()}));
            std::optional<rhi::Surface> surface;
            if (window)
            {
                result.stage = "surface";
                surface.emplace(Take(window->CreateSurface(instance)));
            }
            const auto* presentation = surface ? &*surface : nullptr;
            result.stage = "adapter";
            auto candidates = Take(instance.EnumerateAdapters({presentation, kSceneBindings}));
            if (options.action == Action::ListAdapters)
            {
                Json results = Json::array();
                for (const auto& candidate : candidates)
                {
                    auto record = DescribeAdapter(candidate.adapter);
                    record["rejectionReasons"] = candidate.rejectionReasons;
                    results.push_back(std::move(record));
                }
                std::cout << results.dump(2) << '\n';
                return 0;
            }
            auto selection = rhi::SelectAdapters(std::move(candidates), options.adapter);
            if (selection.attempts.empty() && !options.adapter)
            {
                result.error =
                    rhi::FormatError(rhi::DescribeSelectionFailure(selection, "Viewer device"));
                std::cerr << result.error << '\n';
                return kNoAdapter;
            }
            result.stage = "device";
            auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
                selection, "Viewer device",
                [&](const rhi::AdapterId& id)
                {
                    return instance.CreateDevice(
                        id, {.presentation = presentation, .bindless = kSceneBindings});
                }));
            try
            {
                const bool vulkan = options.backend == rhi::BackendKind::Vulkan;
                result.backend = vulkan ? "Vulkan" : "D3D12";
                result.adapter = device.GetAdapterInfo().name;
                const Json boot{{"event", "device"},
                                {"backend", vulkan ? "vulkan" : "d3d12"},
                                {"profile", vulkan ? "spirv_1_6" : "sm_6_6"},
                                {"binding", vulkan ? "VulkanMutableV1" : "D3d12DirectV1"},
                                {"configuration", ORIGO_VIEWER_BUILD_CONFIGURATION},
                                {"adapter", DescribeAdapter(device.GetAdapterInfo())}};
                std::cout << "ORIGO_VIEWER " << boot.dump() << std::endl;
                result.stage = "shader";
                const auto directory = platform::GetExecutableDirectory();
                if (const auto* error = std::get_if<std::error_code>(&directory))
                {
                    if (*error == std::make_error_code(std::errc::filename_too_long))
                    {
                        throw std::runtime_error("Viewer executable path is too long");
                    }
                    throw std::system_error(*error, "locate Viewer executable");
                }
                const auto shaderDirectory = std::get<std::filesystem::path>(directory) / "shaders";
                const auto shaders = SceneShaders::Load(
                    shaderDirectory / "SceneShaders", window || options.action != Action::Offscreen,
                    options.window.geometryWork.has_value());
                if (window)
                {
                    RunWindow(*window, *surface, device, shaders.GetArtifacts(),
                              shaderDirectory / "DevtoolsOverlay" / "ImGui.orsc", options.window,
                              result);
                }
                else if (options.action == Action::World)
                {
                    RunWorldCheck(device, shaders.GetArtifacts());
                }
                else if (options.action == Action::Capture)
                {
                    CaptureCourtyard(device, shaders.GetArtifacts(), *options.window.shot,
                                     options.captureImage, options.window.geometryWork);
                }
                else
                {
                    RunOffscreenCheck(device, shaders.GetArtifacts());
                }
            }
            catch (...)
            {
                if (const auto error = std::move(device).Shutdown())
                {
                    result.cleanupFailed = true;
                    std::cerr << "Viewer cleanup: " << rhi::FormatError(*error) << '\n';
                }
                throw;
            }
            if (const auto error = std::move(device).Shutdown())
            {
                result.stage = "device shutdown";
                result.cleanupFailed = true;
                throw std::runtime_error(rhi::FormatError(*error));
            }
            std::cout << "ORIGO_VIEWER {\"event\":\"complete\",\"status\":\"passed\"}\n";
            return 0;
        }
    }

    std::string ValidateWindow(int argc, const char* const* argv)
    {
        try
        {
            const auto options = Parse(argc, argv);
            core::Require(!options.action, "expected a Viewer window action");
            return {};
        }
        catch (const std::exception& error)
        {
            return error.what();
        }
    }

    app::RunResult Run(int argc, const char* const* argv, app::RunMode mode)
    {
        std::optional<app::Window> window;
        app::RunResult result;
        try
        {
            const auto options = Parse(argc, argv);
            core::Require(mode == app::RunMode::CommandLine || !options.action,
                          "expected a Viewer window action");
            result.exitCode = Execute(options, window, result);
        }
        catch (const std::exception& error)
        {
            result.error = error.what();
            std::cerr << "Origo Viewer: " << result.error << '\n';
        }
        result.threadQuit = window && window->HasThreadQuit();
        return result;
    }
}
