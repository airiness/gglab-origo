#include "Console.h"
#include "Dispatch.h"
#include "HubFrame.h"
#include "HubSchedule.h"
#include "HubUi.h"

#include <origo/app/ImGuiSession.h>
#include <origo/app/Window.h>
#include <origo/app/WindowSubmission.h>
#include <origo/core/Require.h>
#include <origo/platform/ExecutableDirectory.h>
#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/RhiError.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

#include <imgui.h>

namespace origo::hub
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        constexpr auto kDrainTimeout = std::chrono::seconds(5);
        constexpr auto kDrainPollInterval = std::chrono::milliseconds(5);
        constexpr platform::ClientExtent kInitialExtent{864, 584};

        struct Options
        {
            rhi::BackendKind backend =
                ORIGO_RHI_HAS_VULKAN ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
            std::optional<rhi::AdapterRequest> adapter;
            bool diagnostics = false;
            std::optional<Choice> console;
        };

        Options Parse(int argc, char** argv)
        {
            Options options;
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
                    core::Require(++i < argc, "expected --adapter <uuid|luid:hex>");
                    options.adapter = rhi::ParseAdapterRequest(argv[i]);
                    core::Require(options.adapter.has_value(), "invalid adapter identity");
                }
                else if (arg == "--console")
                {
                    core::Require(!options.console && ++i < argc,
                                  "expected one --console list|interactive|watch");
                    options.console = ParseConsoleMode(argv[i]);
                }
                else if (arg == "--window-diagnostics")
                {
                    options.diagnostics = true;
                }
                else
                {
                    throw std::runtime_error("unknown Hub argument: " + std::string(arg));
                }
            }
            core::Require(!options.console || !options.diagnostics,
                          "--window-diagnostics requires a window");
            return options;
        }

        template <typename T> T Take(std::variant<T, rhi::RhiError> result)
        {
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                throw std::runtime_error(rhi::FormatError(*error));
            }
            return std::get<T>(std::move(result));
        }

        // Keep the original failure if shutdown reports an additional error.
        template <typename T, typename Run> void WithShutdown(T& owner, Run run)
        {
            try
            {
                run();
            }
            catch (...)
            {
                if (const auto error = std::move(owner).Shutdown())
                {
                    std::cerr << "Hub cleanup: " << rhi::FormatError(*error) << '\n';
                }
                throw;
            }
            if (const auto error = std::move(owner).Shutdown())
            {
                throw std::runtime_error("shutdown: " + rhi::FormatError(*error));
            }
        }

        void Drain(app::WindowSubmission& submission, std::exception_ptr& failure)
        {
            const auto deadline = Clock::now() + kDrainTimeout;
            while (submission.IsPending())
            {
                try
                {
                    submission.Settle();
                }
                catch (const std::exception& error)
                {
                    if (!failure)
                    {
                        failure = std::current_exception();
                    }
                    else
                    {
                        std::cerr << "Hub cleanup: " << error.what() << '\n';
                    }
                }
                if (submission.IsPending())
                {
                    if (Clock::now() >= deadline)
                    {
                        // Never destroy GPU owners with a live batch or image credential.
                        std::cerr << "Hub shutdown timed out settling a window image" << std::endl;
                        std::_Exit(EXIT_FAILURE);
                    }
                    std::this_thread::sleep_for(kDrainPollInterval);
                }
            }
        }

        std::optional<Request> RunWindow(app::Window& window, rhi::Device& device,
                                         rhi::Swapchain& swapchain, const Options& options,
                                         const char*& stage, const std::optional<LastRun>& last,
                                         Preferences& preferences)
        {
            stage = "shader";
            const auto path = preferences.directory / "shaders/DevtoolsOverlay/ImGui.orsc";
            HubUi panel(preferences, options.diagnostics);
            app::ImGuiSession ui(device, app::ReadImGuiShader(path, "Hub"));
            stage = "font";
            ui.UploadFont();
            const auto& adapter = device.GetAdapterInfo().name;
            std::cout << "Origo Hub | " << BackendName(options.backend) << " | " << adapter
                      << std::endl;
            stage = "first frame";
            app::WindowSubmission submission(device, swapchain, "Hub");
            std::optional<rhi::SyncPoint> previous;
            HubSchedule schedule;
            bool minimized = false;
            bool running = true;
            std::optional<Request> request;

            const auto tryRender = [&](rhi::Extent2D target)
            {
                if (target != swapchain.GetInfo().extent)
                {
                    submission.RequestRebuild();
                }
                if (submission.NeedsRebuild())
                {
                    if (Take(swapchain.Rebuild(target)) == rhi::RebuildStatus::Deferred)
                    {
                        schedule.RetryFrame(Clock::now());
                        return;
                    }
                    submission.OnRebuilt();
                }
                const auto info = swapchain.GetInfo();
                const auto start = Clock::now();
                schedule.OnFrameStarted(start);
                ui.BeginFrame(info.extent);
                request = panel.Draw(BackendName(options.backend), adapter.c_str(), last);
                ImGui::Render();
                if (request)
                {
                    // Hand off immediately without acquiring another Hub image.
                    return;
                }
                auto frame = BuildFrame(info, ui.GetRenderer(), *ImGui::GetDrawData());
                if (submission.Acquire())
                {
                    schedule.RetryFrame(Clock::now());
                    return;
                }
                previous = submission.Submit(frame.plan, frame.imports, frame.callbacks,
                                             std::move(frame.overlay));
                submission.Settle();
                if (submission.IsPending())
                {
                    schedule.PollLater(Clock::now());
                }
                if (options.diagnostics)
                {
                    std::cout << "Frame " << previous->GetValue() << " generation "
                              << info.generation << " extent " << info.extent.width << 'x'
                              << info.extent.height << " passes " << frame.plan.GetPasses().size();
                    for (const auto& control : panel.GetControls())
                    {
                        std::cout << ' ' << control.name << '=' << control.left << ','
                                  << control.top << ',' << control.right << ',' << control.bottom;
                    }
                    const auto startNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        start.time_since_epoch());
                    std::cout << " startNs=" << startNs.count() << std::endl;
                }
                stage = "frame";
            };

            std::exception_ptr failure;
            try
            {
                window.Show();
                schedule.Reset(Clock::now());
                while (running)
                {
                    bool sawMinimize = false;
                    for (const auto& event : window.PumpEvents())
                    {
                        if (std::holds_alternative<platform::WindowCloseRequested>(event) ||
                            std::holds_alternative<platform::WindowThreadQuit>(event))
                        {
                            running = false;
                            break;
                        }
                        if (std::holds_alternative<platform::WindowMinimized>(event))
                        {
                            sawMinimize = true;
                        }
                        app::FeedImGuiInput(ImGui::GetIO(), event);
                    }
                    if (!running)
                    {
                        break;
                    }
                    const auto extent = window.GetClientExtent();
                    const bool paused = !extent.width || !extent.height;
                    if (sawMinimize || paused != minimized)
                    {
                        // A single pump may contain both minimize and restore.
                        submission.RequestRebuild();
                        if (!paused)
                        {
                            schedule.Reset(Clock::now());
                        }
                        if (paused != minimized && options.diagnostics)
                        {
                            std::cout << (paused ? "Minimized" : "Restored") << std::endl;
                        }
                        minimized = paused;
                    }

                    const auto now = Clock::now();
                    if (previous && schedule.CheckOutputDue(now, minimized))
                    {
                        if (submission.IsPending())
                        {
                            submission.Settle();
                        }
                        if (submission.IsPending() ||
                            Take(device.GetGraphicsQueue().Query(*previous)) !=
                                rhi::CompletionStatus::Completed)
                        {
                            schedule.PollLater(Clock::now());
                        }
                        else
                        {
                            previous.reset();
                            schedule.OutputReady();
                        }
                    }

                    if (!previous && schedule.Plan(Clock::now(), minimized).frameDue)
                    {
                        tryRender({extent.width, extent.height});
                        if (request)
                        {
                            break;
                        }
                    }

                    const auto next = schedule.Plan(Clock::now(), minimized);
                    const auto timeout = app::EventWaitTimeout(Clock::now(), next.wakeDeadline);
                    if (timeout != Clock::duration::zero())
                    {
                        window.WaitForEventsWithTimeout(timeout);
                    }
                }
            }
            catch (...)
            {
                failure = std::current_exception();
            }
            Drain(submission, failure);
            if (failure)
            {
                std::rethrow_exception(failure);
            }
            return request;
        }

        std::optional<Request> Run(const Options& options, const char*& stage,
                                   const std::optional<LastRun>& last,
                                   std::optional<platform::WindowPlacement>& placement,
                                   Preferences& preferences)
        {
            std::cout << "Hub request backend=" << BackendName(options.backend) << " adapter="
                      << (options.adapter ? rhi::FormatAdapterRequest(*options.adapter) : "auto")
                      << std::endl;
            stage = "window";
            app::Window window({.id = L"OrigoHubWindow",
                                .title = L"Origo Hub",
                                .clientExtent = kInitialExtent,
                                .showWithoutActivation = options.diagnostics,
                                .preciseEventWait = true});
            if (placement)
            {
                window.RestorePlacement(*placement);
            }
            std::optional<Request> request;
            stage = "instance";
            auto instance = Take(rhi::Instance::Create({options.backend, true}));
            if (options.diagnostics)
            {
                for (const auto& detail : instance.GetBackendDetails())
                {
                    std::cout << detail.label << ": " << detail.value << '\n';
                }
            }
            stage = "surface";
            auto surface = Take(window.CreateSurface(instance));
            stage = "adapter";
            auto selection = rhi::SelectAdapters(
                Take(instance.EnumerateAdapters({&surface, kUiBindings})), options.adapter);
            if (selection.attempts.empty())
            {
                throw std::runtime_error(
                    rhi::FormatError(rhi::DescribeSelectionFailure(selection, "Hub device")));
            }
            stage = "device";
            auto device = Take(rhi::CreateOnSelectedAdapter<rhi::Device>(
                selection, "Hub device",
                [&](const rhi::AdapterId& id)
                {
                    return instance.CreateDevice(
                        id, {.presentation = &surface, .bindless = kUiBindings});
                }));
            WithShutdown(device,
                         [&]
                         {
                             stage = "swapchain";
                             const auto extent = window.GetClientExtent();
                             auto swapchain = Take(
                                 rhi::Swapchain::Create(device, device.GetGraphicsQueue(), surface,
                                                        {{extent.width, extent.height}}));
                             WithShutdown(swapchain,
                                          [&]
                                          {
                                              request =
                                                  RunWindow(window, device, swapchain, options,
                                                            stage, last, preferences);
                                              stage = "swapchain shutdown";
                                          });
                             stage = "device shutdown";
                         });
            if (request)
            {
                // A close or quit received while draining takes precedence over the click.
                for (const auto& event : window.PumpEvents())
                {
                    if (std::holds_alternative<platform::WindowCloseRequested>(event) ||
                        std::holds_alternative<platform::WindowThreadQuit>(event))
                    {
                        return {};
                    }
                }
                placement = window.GetPlacement();
            }
            return request;
        }

    }
}

int main(int argc, char** argv)
{
    using namespace origo::hub;
    if (argc == 2 && std::string_view(argv[1]) == "--help")
    {
        std::cout << "Usage: origo-hub [--backend vulkan|d3d12] [--adapter <uuid|luid:hex>] "
                     "[--window-diagnostics | --console list|interactive|watch]\n";
        return 0;
    }
    const char* stage = "arguments";
    try
    {
        const auto options = Parse(argc, argv);
        const QuitQuery consumeQuit = origo::app::Window::ConsumeThreadQuit;
        if (options.console)
        {
            stage = "console";
            const auto result =
                RunConsole({*options.console, options.backend, options.adapter}, consumeQuit);
            return result.cancelled && !result.exitCode ? 130 : result.exitCode;
        }
        stage = "settings";
        const auto directory = origo::platform::GetExecutableDirectory();
        if (const auto* error = std::get_if<std::error_code>(&directory))
        {
            throw std::system_error(*error, "locate Hub executable");
        }
        Preferences preferences(std::get<std::filesystem::path>(directory));
        if (!preferences.warning.empty())
        {
            std::cerr << preferences.warning << std::endl;
        }
        std::optional<origo::platform::WindowPlacement> placement;
        const auto exitCode =
            Dispatch([&](const std::optional<LastRun>& last)
                     { return Run(options, stage, last, placement, preferences); },
                     [&](const Request& request)
                     {
                         stage = "settings";
                         preferences.saved.last = request;
                         preferences.Save();
                         if (!preferences.warning.empty())
                         {
                             std::cerr << preferences.warning << std::endl;
                         }
                         stage = ApplicationName(request.choice);
                         const auto command = MakeCommand(request, options.diagnostics);
                         std::cout << "Hub launch " << command.Preview() << std::endl;
                         return command.Run(consumeQuit);
                     },
                     consumeQuit);
        if (options.diagnostics)
        {
            std::cout << "Hub closed" << std::endl;
        }
        return exitCode;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Origo Hub (" << stage << "): " << error.what() << '\n';
        return 1;
    }
}
