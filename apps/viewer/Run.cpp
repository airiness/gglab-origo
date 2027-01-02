#include <origo/viewer/Run.h>

#include "DetailedExport.h"
#include "OffscreenCheck.h"
#include "OffscreenReceipts.h"
#include "SceneShaders.h"
#include "ViewerAdapters.h"
#include "ViewerDiagnostics.h"
#include "ViewerError.h"
#include <origo/viewer/ViewerScene.h>
#include "ViewOptions.h"
#if ORIGO_VIEWER_WINDOW
#include "WindowHost.h"
#endif

#include <origo/core/Require.h>
#include <origo/platform/ExecutableDirectory.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/RhiError.h>
#include <origo/rhi/Surface.h>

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
        constexpr int kNoAdapter = 77;

        enum class Action
        {
            Offscreen,
            World,
            Capture,
            Benchmark,
            Profile,
            ListAdapters,
            Help
        };

        struct Options
        {
            rhi::BackendKind backend =
                ORIGO_RHI_HAS_VULKAN ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
            std::optional<Action> action;
            std::optional<rhi::AdapterRequest> adapter;
            ViewOptions view;
            std::filesystem::path captureImage;
            std::filesystem::path detailedDirectory;
            BenchmarkOptions benchmark{};
            bool receipts = false;
            std::string_view profile;
        };

        template <typename T> T ParseUnsigned(std::string_view text, const char* error)
        {
            T value{};
            const auto* end = text.data() + text.size();
            const auto parsed = std::from_chars(text.data(), end, value);
            core::Require(parsed.ec == std::errc{} && parsed.ptr == end, error);
            return value;
        }

        Options Parse(int argc, const char* const* argv)
        {
            Options options;
            bool courtyardRequested = false;
            bool producerRequested = false;
            std::optional<bool> light;
            std::optional<uint32_t> meshCapacity;
            auto& selection = options.view.selection;
#if ORIGO_VIEWER_WINDOW
            bool pacingRequested = false;
#endif
            auto& work = options.view.work;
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
                else if (arg == "--profile-offscreen")
                {
                    core::Require(!options.action && ++i < argc,
                                  "expected --profile-offscreen <mode>");
                    options.action = Action::Profile;
                    options.profile = argv[i];
                }
#if ORIGO_VIEWER_WINDOW
                else if (arg == "--vsync")
                {
                    core::Require(!options.view.vsync.has_value() && ++i < argc,
                                  "expected one --vsync on|off");
                    const std::string_view value = argv[i];
                    core::Require(value == "on" || value == "off", "expected --vsync on|off");
                    options.view.vsync = value == "on";
                }
                else if (arg == "--window-fps")
                {
                    core::Require(!pacingRequested && ++i < argc,
                                  "expected one --window-fps <hz|uncapped>");
                    pacingRequested = true;
                    auto& pacing = options.view.pacing;
                    if (std::string_view(argv[i]) == "uncapped")
                    {
                        pacing.pacing = app::FramePacing::Uncapped;
                    }
                    else
                    {
                        pacing.targetHz = ParseUnsigned<uint32_t>(argv[i], "invalid --window-fps");
                        // Validate against the same clock as the host before creating a device.
                        static_cast<void>(app::FramePacer{pacing});
                    }
                }
#endif
                else if (arg == "--window-diagnostics")
                {
                    options.view.diagnostics = true;
                }
#if ORIGO_VIEWER_CAPTURE
                else if (arg == "--capture-work-ready")
                {
                    options.view.captureWorkReady = true;
                }
                else if (arg == "--capture-work-once")
                {
                    core::Require(!options.view.captureWorkOnce && ++i < argc,
                                  "expected one --capture-work-once <attempt>");
                    options.view.captureWorkOnce =
                        ParseUnsigned<uint64_t>(argv[i], "invalid Work attempt");
                    core::Require(options.view.captureWorkOnce > 0,
                                  "Work attempt must be positive");
                }
                else if (arg == "--capture-submissions")
                {
                    options.view.captureSubmissions = true;
                }
#if ORIGO_VIEWER_LIVE
                else if (arg == "--capture-live")
                {
                    core::Require(!options.view.captureLive, "expected one --capture-live");
                    options.view.captureLive = true;
                }
                else if (arg == "--capture-live-work")
                {
                    core::Require(!options.view.captureLiveWork,
                                  "expected one --capture-live-work");
                    options.view.captureLiveWork = true;
                }
#if ORIGO_VIEWER_CAPTURE_IO
                else if (arg == "--capture-live-export")
                {
                    core::Require(!options.view.captureLiveExport,
                                  "expected one --capture-live-export");
                    options.view.captureLiveExport = true;
                }
#endif
#endif
#endif
                else if (arg == "--scene-producer")
                {
                    core::Require(!producerRequested && ++i < argc,
                                  "expected one --scene-producer direct|mesh");
                    producerRequested = true;
                    const std::string_view value = argv[i];
                    core::Require(value == "direct" || value == "mesh",
                                  "expected --scene-producer direct|mesh");
                    if (value == "mesh")
                    {
                        selection.mesh.emplace();
                    }
                }
                else if (arg == "--directional-light")
                {
                    core::Require(!light && ++i < argc, "expected one --directional-light on|off");
                    const std::string_view value = argv[i];
                    core::Require(value == "on" || value == "off",
                                  "expected --directional-light on|off");
                    light = value == "on";
                }
                else if (arg == "--mesh-capacity")
                {
                    core::Require(!meshCapacity && ++i < argc,
                                  "expected one --mesh-capacity <sections>");
                    meshCapacity = ParseUnsigned<uint32_t>(argv[i], "invalid Mesh capacity");
                }
                else if (arg == "--geometry-work")
                {
                    core::Require(!work.request && ++i < argc,
                                  "expected one --geometry-work [detailed:]auto|<capacity>");
                    auto& request = work.request.emplace();
                    std::string_view text = argv[i];
                    constexpr std::string_view detailed = "detailed:";
                    if (text.starts_with(detailed))
                    {
                        request.inspection = render::GeometryWorkInspection::Detailed;
                        text.remove_prefix(detailed.size());
                    }
                    if (text != "auto")
                    {
                        request.capacity = ParseUnsigned<uint32_t>(
                            text, "expected auto or an unsigned geometry work capacity");
                    }
                }
                else if (arg == "--work-budget")
                {
                    core::Require(!work.budgetBytes && ++i < argc,
                                  "expected one --work-budget <bytes>");
                    work.budgetBytes = ParseUnsigned<uint64_t>(argv[i], "invalid work budget");
                }
                else if (arg == "--work-poll-interval")
                {
                    core::Require(!work.pollInterval && ++i < argc,
                                  "expected one --work-poll-interval <submissions>");
                    work.pollInterval =
                        ParseUnsigned<uint32_t>(argv[i], "invalid work poll interval");
                    core::Require(*work.pollInterval > 0, "work poll interval must be positive");
                }
                else if (arg == "--courtyard")
                {
                    courtyardRequested = true;
                }
                else if (arg == "--raster-fixture")
                {
                    options.view.courtyard = false;
                }
                else if (arg == "--courtyard-shot")
                {
                    core::Require(!options.view.shot && ++i < argc,
                                  "expected one --courtyard-shot overview|reverse|reverse-edited");
                    const std::string_view name = argv[i];
                    for (const auto shot : {CourtyardShot::Overview, CourtyardShot::Reverse,
                                            CourtyardShot::ReverseEdited})
                    {
                        if (name == GetShotName(shot))
                        {
                            options.view.shot = shot;
                            break;
                        }
                    }
                    core::Require(options.view.shot.has_value(), "unknown courtyard shot");
                }
                else if (arg == "--execution-receipts" && !options.receipts)
                {
                    options.receipts = true;
                }
                else if (arg == "--export-detailed")
                {
                    core::Require(options.detailedDirectory.empty() && ++i < argc && *argv[i],
                                  "expected one --export-detailed <new-directory>");
                    options.detailedDirectory = argv[i];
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
                else if (arg == "--measure-display")
                {
                    core::Require(options.view.displayMeasurement.empty() && ++i < argc,
                                  "expected one --measure-display hidden|compact|expanded");
                    options.view.displayMeasurement = argv[i];
                    const auto mode = options.view.displayMeasurement;
                    core::Require(mode == "hidden" || mode == "compact" || mode == "expanded",
                                  "invalid display state");
                }
                else if (arg == "--profile-window")
                {
                    core::Require(options.view.profile.empty() && ++i < argc,
                                  "expected one --profile-window cpu|graph|all");
                    options.view.profile = argv[i];
                    core::Require(options.view.profile == "cpu" ||
                                      options.view.profile == "graph" ||
                                      options.view.profile == "all",
                                  "invalid window profile");
                }
                else if (arg == "--profile-budget")
                {
                    core::Require(!options.benchmark.budgetBytes && ++i < argc,
                                  "expected one --profile-budget <bytes>");
                    options.benchmark.budgetBytes =
                        ParseUnsigned<size_t>(argv[i], "invalid profile budget");
                }
                else if (arg == "--profile-deadline-ms")
                {
                    core::Require(!options.benchmark.deadlineMs && ++i < argc,
                                  "expected one --profile-deadline-ms <milliseconds>");
                    options.benchmark.deadlineMs =
                        ParseUnsigned<uint32_t>(argv[i], "invalid collection deadline");
                    core::Require(*options.benchmark.deadlineMs > 0,
                                  "expected a positive deadline");
                }
                else if (arg == "--benchmark-offscreen" || arg == "--benchmark-profile" ||
                         arg == "--measure-offscreen")
                {
                    core::Require(!options.action && argc - i > 3,
                                  "expected --benchmark-offscreen <warmup> <frames> 1080|1440");
                    options.action = Action::Benchmark;
                    auto& benchmark = options.benchmark;
                    if (arg == "--benchmark-profile")
                    {
                        core::Require(
                            argc - i > 4,
                            "expected --benchmark-profile "
                            "counters|scopes|both|graph|selected|all <warmup> <frames> 1080|1440");
                        benchmark.mode = argv[++i];
                        core::Require(benchmark.mode == "counters" || benchmark.mode == "scopes" ||
                                          benchmark.mode == "both" || benchmark.mode == "graph" ||
                                          benchmark.mode == "selected" || benchmark.mode == "all",
                                      "invalid benchmark mode");
                    }
                    else if (arg == "--measure-offscreen")
                    {
                        core::Require(argc - i > 5, "expected --measure-offscreen cpu|graph|all "
                                                    "<warmup> <frames> 1080|1440 <file.json>");
                        benchmark.mode = argv[++i];
                        core::Require(benchmark.mode == "cpu" || benchmark.mode == "graph" ||
                                          benchmark.mode == "all",
                                      "invalid measurement mode");
                    }
                    benchmark.warmup = ParseUnsigned<uint32_t>(argv[++i], "invalid warmup count");
                    benchmark.frames = ParseUnsigned<uint32_t>(argv[++i], "invalid frame count");
                    const auto height = ParseUnsigned<uint32_t>(argv[++i], "invalid height");
                    core::Require(benchmark.warmup >= 2 && benchmark.frames > 0,
                                  "expected at least two warmup frames and one measured frame");
                    core::Require(height == 1080 || height == 1440, "expected height 1080 or 1440");
                    benchmark.extent = {height * 16 / 9, height};
                    if (arg == "--measure-offscreen")
                    {
                        benchmark.report = argv[++i];
                        core::Require(benchmark.report.extension() == ".json" &&
                                          !std::filesystem::exists(benchmark.report),
                                      "measurement needs a new .json file");
                    }
                }
                else if (arg == "--animation-time")
                {
                    core::Require(!options.view.animationTime && ++i < argc,
                                  "expected one --animation-time <seconds>");
                    const std::string_view text = argv[i];
                    const auto* end = text.data() + text.size();
                    double seconds = 0;
                    const auto parsed = std::from_chars(text.data(), end, seconds);
                    core::Require(parsed.ec == std::errc{} && parsed.ptr == end &&
                                      std::isfinite(seconds) && seconds >= 0,
                                  "--animation-time requires finite, nonnegative seconds");
                    options.view.animationTime = seconds;
                }
                else
                {
                    throw std::runtime_error(std::format("unknown option {}", arg));
                }
            }
#if ORIGO_VIEWER_WINDOW
            core::Require(!pacingRequested || !options.action, "--window-fps requires a window");
            core::Require(!options.view.vsync.has_value() || !options.action,
                          "--vsync requires a window");
#else
            core::Require(options.action.has_value(),
                          "Viewer built without window support. Select an offscreen action.");
#endif
#if ORIGO_VIEWER_CAPTURE
            core::Require(!options.view.captureSubmissions ||
                              (!options.action && options.view.displayMeasurement.empty()),
                          "--capture-submissions requires a window outside display measurement");
#if ORIGO_VIEWER_LIVE
            core::Require(
                !options.view.captureLive ||
                    (options.view.captureSubmissions && !options.view.shot),
                "--capture-live requires --capture-submissions and an interactive window");
#if ORIGO_VIEWER_CAPTURE_IO
            core::Require(!options.view.captureLiveExport || options.view.captureLive,
                          "--capture-live-export requires --capture-live");
#endif
            core::Require(!options.view.captureLiveWork ||
                              (options.view.captureLive && options.view.captureWorkReady),
                          "--capture-live-work requires --capture-live and --capture-work-ready");
#endif
            if (options.view.captureWorkOnce || options.view.captureWorkReady)
            {
                options.view.captureWorkReady = true;
                core::Require(options.view.captureSubmissions &&
                                  work.Inspection() == render::GeometryWorkInspection::Statistics,
                              "Work investigation requires --capture-submissions and Statistics");
                // Configure once at startup. Never resize a running session to admit a job.
                if (!work.budgetBytes)
                {
                    auto detailed = work;
                    detailed.request->inspection = render::GeometryWorkInspection::Detailed;
                    work.budgetBytes = detailed.Budget().maxOutstandingBytes;
                }
            }
#endif
            if (!options.view.displayMeasurement.empty())
            {
                core::Require(
                    !options.action && options.view.courtyard && !options.view.shot &&
                        options.view.profile.empty() && !options.view.diagnostics &&
                        !work.request && light.value_or(true) &&
                        options.view.animationTime.value_or(0) == 0,
                    "display measurement requires the default courtyard without extra diagnostics");
                options.view.animationTime = 0;
                options.view.profile = "all";
            }
            core::Require(options.view.profile.empty() || !options.action,
                          "--profile-window requires a window");
            core::Require(!options.benchmark.report.empty() ||
                              (!options.benchmark.deadlineMs && !options.benchmark.budgetBytes),
                          "profile limits require --measure-offscreen");
#if !ORIGO_VIEWER_PROFILING
            core::Require(options.view.profile.empty() && options.benchmark.mode.empty(),
                          "Viewer built without profiling");
#endif
            const bool offscreenShot =
                options.action == Action::Capture || options.action == Action::Benchmark;
            core::Require(
                !options.receipts || options.action == Action::Capture ||
                    !options.benchmark.report.empty(),
                "--execution-receipts requires --capture-offscreen or --measure-offscreen");
            core::Require(options.detailedDirectory.empty() ||
                              (options.action == Action::Capture &&
                               work.Inspection() == render::GeometryWorkInspection::Detailed),
                          "--export-detailed requires --capture-offscreen and Detailed work");
            core::Require(!options.adapter || !options.action ||
                              options.action == Action::Offscreen ||
                              options.action == Action::World ||
                              options.action == Action::Profile || offscreenShot,
                          "--adapter requires a window or an offscreen run");
            core::Require(!options.view.diagnostics || !options.action,
                          "--window-diagnostics requires a window");
            core::Require(!work.budgetBytes || work.request,
                          "--work-budget requires --geometry-work");
            core::Require(!work.pollInterval || (work.request && options.view.shot),
                          "--work-poll-interval requires --geometry-work and --courtyard-shot");
            core::Require(!work.request || !options.action || offscreenShot,
                          "--geometry-work requires a window or an offscreen courtyard shot");
            core::Require(!offscreenShot || options.view.shot,
                          "offscreen courtyard runs require --courtyard-shot");
            core::Require(options.benchmark.report.empty() ||
                              (!work.pollInterval && !work.budgetBytes),
                          "measurement uses a fixed work budget and poll interval");
            core::Require(options.view.courtyard ||
                              (!options.action && !courtyardRequested && !options.view.shot),
                          "--raster-fixture requires a window and cannot be combined with "
                          "--courtyard or --courtyard-shot");
            core::Require((!courtyardRequested && !options.view.shot) || !options.action ||
                              offscreenShot,
                          "the courtyard requires a window or an offscreen courtyard shot");
            core::Require(!options.view.animationTime ||
                              (!options.action && options.view.courtyard && !options.view.shot),
                          "--animation-time requires an interactive courtyard");
            core::Require(!(producerRequested || light) ||
                              (options.view.courtyard && (!options.action || offscreenShot)),
                          "scene producer and lighting require a courtyard run");
            core::Require(!meshCapacity || selection.mesh,
                          "--mesh-capacity requires --scene-producer mesh");
            selection.directionalLight = options.view.courtyard && light.value_or(!selection.mesh);
            // The Detailed archive schema includes a required directional light.
            core::Require(options.detailedDirectory.empty() || selection.directionalLight,
                          "--export-detailed requires a lit Direct courtyard shot");
            if (selection.mesh)
            {
                core::Require(!selection.directionalLight, "Mesh requires --directional-light off");
                core::Require(options.view.displayMeasurement.empty() &&
                                  options.benchmark.report.empty(),
                              "Viewer measurement reports require the Direct producer");
#if ORIGO_VIEWER_CAPTURE
                core::Require(!options.view.captureSubmissions,
                              "Viewer submission evidence requires the Direct producer");
#endif
                selection.mesh->experimentalCapacity = meshCapacity;
                const auto capacity = meshCapacity.value_or(kCourtyardMapCapacity);
                core::Require(capacity <= kCourtyardMapCapacity,
                              "Mesh capacity exceeds courtyard material map capacity");
                core::Require(
                    !work.request ||
                        (work.request->capacity.value_or(kCourtyardMapCapacity) == capacity &&
                         work.request->frustumCulling == selection.mesh->frustumCulling),
                    "Mesh and --geometry-work must agree on capacity and culling");
                // The two capture publications must match pixel for pixel. A partial GPU
                // prefix need not retain the same sections on the next publication.
                core::Require(options.action != Action::Capture || !capacity ||
                                  capacity == kCourtyardMapCapacity,
                              "Repeat capture requires full or zero Mesh capacity");
            }
            const auto maps = options.view.courtyard ? kCourtyardMapCapacity : kFixtureMapCapacity;
            if (work.request && work.request->capacity > maps)
            {
                throw std::runtime_error(
                    std::format("--geometry-work capacity {} exceeds the {} limit of {}",
                                *work.request->capacity,
                                options.view.courtyard ? "courtyard" : "raster fixture", maps));
            }
            return options;
        }

        struct ViewerRun
        {
            app::RunResult result;
#if ORIGO_VIEWER_WINDOW
            std::optional<app::Window> window;
#endif
            int Execute(const Options& options);
        };

        int ViewerRun::Execute(const Options& options)
        {
            if (options.action == Action::Help)
            {
                std::cout
                    << "Usage: origo-viewer [--offscreen-check|--world-check] "
                       "[--backend vulkan|d3d12] "
                       "[--adapter <uuid|luid:hex>]\n"
                       "       origo-viewer --list-adapters [--backend vulkan|d3d12]\n"
#if ORIGO_VIEWER_WINDOW
                       "       --courtyard opens the First World sculpture courtyard (default)\n"
                       "       --raster-fixture opens the two-instance raster fixture\n"
                       "       --animation-time <seconds> opens the courtyard paused at a "
                       "fixed pose\n"
                       "       --window-fps <hz|uncapped> limits frame starts (default "
                    << app::FramePacerDesc{}.targetHz
                    << " Hz)\n"
                       "       --vsync on|off selects window presentation (default on); off allows "
                       "tearing without changing the frame limit\n"
                       "       --profile-window cpu|graph|all enables rolling history\n"
                       "       --measure-display hidden|compact|expanded samples the fixed "
                       "courtyard window\n"
                       "       --window-diagnostics logs window controls and submissions\n"
#if ORIGO_VIEWER_CAPTURE
                       "       --capture-submissions correlates existing window evidence\n"
#if ORIGO_VIEWER_LIVE
                       "       --capture-live shares read-only summaries with this Windows logon\n"
                       "       --capture-live-work also accepts next Detailed requests with "
                       "--capture-work-ready\n"
#if ORIGO_VIEWER_CAPTURE_IO
                       "       --capture-live-export allows freezing submissions and saving "
                       "packages here\n"
#endif
#endif
                       "       --capture-work-ready preloads Detailed for future panel requests\n"
                       "       --capture-work-once <attempt> requests Detailed once on a "
                       "Statistics window\n"
#endif
#else
                       "       Offscreen build. An explicit action is required.\n"
#endif
                       "       --courtyard-shot overview|reverse|reverse-edited selects a fixed "
                       "view\n"
                       "       --capture-offscreen <image.ppm> captures that shot without a "
                       "window\n"
                       "       --execution-receipts records offscreen capture or measurement "
                       "attempts\n"
                       "       --export-detailed <new-directory> saves each delivered Detailed "
                       "observation for a lit Direct offscreen shot\n"
                       "       --benchmark-offscreen <warmup> <frames> 1080|1440 runs that shot "
                       "continuously without screenshots\n"
                       "       --benchmark-profile counters|scopes|both|graph|selected|all "
                       "<warmup> <frames> 1080|1440 records coverage without export\n"
                       "       --measure-offscreen cpu|graph|all <warmup> <frames> 1080|1440 "
                       "<file.json>\n"
                       "         [--profile-budget <bytes>] [--profile-deadline-ms "
                       "<milliseconds>]\n"
                       "       --profile-offscreen off|reader|cpu|counters|profile|both runs the "
                       "offscreen scene and composite workload\n"
                       "       --scene-producer direct|mesh selects courtyard rendering "
                       "(default direct)\n"
                       "       --directional-light on|off defaults to on for Direct and must "
                       "be off for Mesh\n"
                       "       --mesh-capacity <sections> permits experimental truncation "
                       "(default full)\n"
                       "       --geometry-work auto|<capacity> requests scene statistics\n"
                       "       --geometry-work detailed:auto|detailed:<capacity> checks generated "
                       "work\n"
                       "       --work-budget <bytes> limits outstanding observations\n"
                       "       --work-poll-interval <submissions> defers collection on fixed "
                       "shots\n";
                return 0;
            }
#if ORIGO_VIEWER_WINDOW
            if (!options.action)
            {
                result.stage = "window";
                window.emplace(DescribeViewerWindow(options.view));
            }
#endif
            std::optional<OffscreenReceipts> receipts;
            if (options.receipts)
            {
                constexpr size_t kCapturePublications = 2;
                receipts.emplace(options.action == Action::Capture
                                     ? kCapturePublications
                                     : size_t{options.benchmark.warmup} + options.benchmark.frames);
            }
            result.stage = "instance";
            auto instance = Take(rhi::Instance::Create({options.backend, !options.action}));
            std::optional<rhi::Surface> surface;
#if ORIGO_VIEWER_WINDOW
            if (window)
            {
                result.stage = "surface";
                surface.emplace(Take(window->CreateSurface(instance)));
            }
#endif
            const auto* presentation = surface ? &*surface : nullptr;
            result.stage = "adapter";
            const bool mesh = options.view.selection.mesh.has_value();
            const auto bindings = ViewerBindings(mesh);
            auto candidates = Take(instance.EnumerateAdapters({presentation, bindings}));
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
            const auto role = mesh ? "Viewer Mesh device" : "Viewer device";
            auto selection = SelectViewerAdapters(std::move(candidates), options.adapter, mesh);
            if (mesh)
            {
                for (const auto& candidate : selection.candidates)
                {
                    Emit({{"event", "mesh-candidate"},
                          {"adapter", DescribeAdapter(candidate.adapter)},
                          {"limits", DescribeMeshLimits(candidate.meshShader)},
                          {"rejectionReasons", candidate.rejectionReasons}});
                }
            }
            if (selection.attempts.empty() && !options.adapter && !mesh)
            {
                result.error =
                    rhi::FormatError(rhi::DescribeSelectionFailure(selection, "Viewer device"));
                std::cerr << result.error << '\n';
                return kNoAdapter;
            }
            result.stage = "device";
            auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
                selection, role,
                [&](const rhi::AdapterId& id)
                {
                    return instance.CreateDevice(
                        id, {.presentation = presentation, .bindless = bindings});
                }));
            try
            {
                const bool vulkan = options.backend == rhi::BackendKind::Vulkan;
                result.backend = vulkan ? "Vulkan" : "D3D12";
                result.adapter = device.GetAdapterInfo().name;
                Json boot{{"event", "device"},
                          {"backend", vulkan ? "vulkan" : "d3d12"},
                          {"profile", vulkan ? "spirv_1_6" : "sm_6_6"},
                          {"binding", vulkan ? "VulkanMutableV1" : "D3d12DirectV1"},
                          {"configuration", ORIGO_VIEWER_BUILD_CONFIGURATION},
                          {"adapter", DescribeAdapter(device.GetAdapterInfo())}};
                if (mesh)
                {
                    const auto actual = device.GetBindlessInfo();
                    CheckMeshBindings(actual, vulkan ? rhi::BindlessStrategy::VulkanMutableV1
                                                     : rhi::BindlessStrategy::D3d12DirectV1);
                    boot["sceneProducer"] = "mesh";
                    boot["meshEnabled"] = DescribeMeshLimits(actual->meshShader);
                }
                std::cout << "ORIGO_VIEWER " << boot.dump() << std::endl;
                if (receipts)
                {
                    Json runtime = Json::object();
                    for (const auto& detail : instance.GetBackendDetails())
                    {
                        runtime[detail.key] = detail.value;
                    }
                    const auto binding = device.GetBindlessInfo();
                    core::Require(binding && binding->strategy ==
                                                 (vulkan ? rhi::BindlessStrategy::VulkanMutableV1
                                                         : rhi::BindlessStrategy::D3d12DirectV1),
                                  "Unexpected device binding");
                    Emit({{"event", "execution-runtime"}, {"details", std::move(runtime)}});
                }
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
                auto inspection = options.view.work.Inspection();
#if ORIGO_VIEWER_CAPTURE
                if (options.view.captureWorkReady)
                {
                    inspection = render::GeometryWorkInspection::Detailed;
                }
#endif
                const auto shaders =
                    SceneShaders::Load(shaderDirectory / "SceneShaders",
                                       options.action != Action::Offscreen, inspection, mesh);
                if (options.action == Action::World)
                {
                    RunWorldCheck(device, shaders.GetArtifacts());
                }
                else if (options.action == Action::Capture)
                {
                    const auto shot = *options.view.shot;
                    std::optional<DetailedExport> detailed;
                    if (!options.detailedDirectory.empty())
                    {
                        detailed.emplace(options.detailedDirectory);
                    }
                    try
                    {
                        CaptureCourtyard(device, shaders.GetArtifacts(), shot, options.captureImage,
                                         options.view.selection, options.view.work,
                                         detailed ? &*detailed : nullptr,
                                         receipts ? &*receipts : nullptr);
                    }
                    catch (...)
                    {
                        // A producer rejection can still carry identity-checked failure evidence.
                        if (detailed)
                        {
                            try
                            {
                                detailed->Write(boot, shot);
                            }
                            catch (const std::exception& error)
                            {
                                std::cerr << "Detailed export: " << error.what() << '\n';
                            }
                        }
                        throw;
                    }
                    if (detailed)
                    {
                        detailed->Write(boot, shot);
                    }
                }
                else if (options.action == Action::Profile)
                {
                    ProfileOffscreen(device, shaders.GetArtifacts(), options.profile);
                }
                else if (options.action == Action::Benchmark)
                {
                    BenchmarkCourtyard(device, shaders.GetArtifacts(), *options.view.shot,
                                       options.benchmark, options.view.selection, options.view.work,
                                       boot, receipts ? &*receipts : nullptr);
                }
                else if (options.action == Action::Offscreen)
                {
                    RunOffscreenCheck(device, shaders.GetArtifacts());
                }
#if ORIGO_VIEWER_WINDOW
                else
                {
                    RunWindow(*window, *surface, device, shaders.GetArtifacts(),
                              shaderDirectory / "DevtoolsOverlay" / "ImGui.orsc", options.view,
                              boot, result);
                }
#endif
            }
            catch (...)
            {
                if (const auto error = std::move(device).Shutdown())
                {
                    result.cleanupFailed = true;
                    std::cerr << "Viewer cleanup: " << rhi::FormatError(*error) << '\n';
                }
                if (receipts)
                {
                    receipts->Write();
                }
                throw;
            }
            if (receipts)
            {
                receipts->Write();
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
        ViewerRun run;
        auto& result = run.result;
        try
        {
            const auto options = Parse(argc, argv);
            core::Require(mode == app::RunMode::CommandLine || !options.action,
                          "expected a Viewer window action");
            result.exitCode = run.Execute(options);
        }
        catch (const std::exception& error)
        {
            result.error = error.what();
            std::cerr << "Origo Viewer: " << result.error << '\n';
        }
#if ORIGO_VIEWER_WINDOW
        result.threadQuit = run.window && run.window->HasThreadQuit();
#endif
        return std::move(run.result);
    }
}
