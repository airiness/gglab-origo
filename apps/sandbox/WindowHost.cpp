#include "WindowHost.h"

#include "AdapterDiagnostics.h"
#include "ClearCapture.h"
#include "CommandLine.h"
#include "DrawTriangle.h"
#include "ManualWindowFrame.h"

#if ORIGO_SANDBOX_HAS_OVERLAY
#include "GraphOverlay.h"
#endif

#include <origo/platform/Win32Window.h>
#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/Surface.h>
#include <origo/rhi/Swapchain.h>
#include <origo/rhi/RhiError.h>

#include <chrono>
#include <cstdlib>
#include <exception>
#include <format>
#include <iostream>
#include <limits>
#include <thread>
#include <utility>

namespace origo::sandbox
{
    class GraphOverlay;

    namespace
    {
        constexpr auto kRedHold = std::chrono::seconds(1);
        constexpr uint32_t kRetryMs = 16;

        constexpr auto kShutdownBudget = std::chrono::seconds(5);

        ExitCode PrintWindowError(app::RunResult& run, const std::string& message)
        {
            if (run.error.empty())
            {
                run.error = message;
            }
            std::cerr << message << '\n';
            return ExitCode::Failure;
        }

        ExitCode PrintWindowError(app::RunResult& run, const platform::WindowError& error)
        {
            return PrintWindowError(
                run, std::format("{}: Win32 error {}", error.operation, error.nativeCode));
        }

#if ORIGO_SANDBOX_HAS_OVERLAY
        void RouteOverlayInput(GraphOverlay& overlay, const platform::WindowEvent& event)
        {
            if (const auto* moved = std::get_if<platform::PointerMoved>(&event))
            {
                overlay.MousePosition(static_cast<float>(moved->x), static_cast<float>(moved->y));
            }
            else if (const auto* wheel = std::get_if<platform::PointerScrolled>(&event))
            {
                overlay.MouseWheel(wheel->deltaX, wheel->deltaY);
            }
            else if (std::holds_alternative<platform::PointerLeft>(event))
            {
                constexpr auto outside = std::numeric_limits<float>::lowest();
                overlay.MousePosition(outside, outside);
            }
            else if (const auto* button = std::get_if<platform::PointerButtonChanged>(&event);
                     button && button->button == platform::PointerButton::Left)
            {
                overlay.MousePosition(static_cast<float>(button->x), static_cast<float>(button->y));
                overlay.MouseButton(button->pressed);
            }
            else if (std::holds_alternative<platform::PointerCaptureLost>(event))
            {
                overlay.MouseButton(false);
            }
            else if (const auto* focus = std::get_if<platform::FocusChanged>(&event))
            {
                overlay.Focus(focus->focused);
            }
        }
#endif

        const char* GetFormatName(rhi::TextureFormat format)
        {
            switch (format)
            {
            case rhi::TextureFormat::Rgba8Unorm:
                return "RGBA8_UNORM";
            case rhi::TextureFormat::Rgba8Srgb:
                return "RGBA8_SRGB";
            case rhi::TextureFormat::Bgra8Unorm:
                return "BGRA8_UNORM";
            case rhi::TextureFormat::Bgra8Srgb:
                return "BGRA8_SRGB";
            case rhi::TextureFormat::D32Float:
                return "D32_FLOAT";
            }
            return "unknown format";
        }

        ExitCode PrintWindowError(app::RunResult& run, const rhi::RhiError& error)
        {
            return PrintWindowError(run, rhi::FormatError(error));
        }

        void PrintSwapchain(const rhi::SwapchainInfo& info)
        {
            std::cout << "Swapchain generation " << info.generation << ": " << info.extent.width
                      << 'x' << info.extent.height << ", " << GetFormatName(info.format) << ", "
                      << info.imageCount << " images, "
                      << (info.presentMode == rhi::PresentMode::Mailbox ? "MAILBOX" : "FIFO")
                      << std::endl;
        }

        bool HasPendingFrame(const ManualWindowFrame& manual,
                             [[maybe_unused]] GraphOverlay* overlay)
        {
#if ORIGO_SANDBOX_HAS_OVERLAY
            if (overlay)
            {
                return overlay->HasPendingWindowWork();
            }
#endif
            return manual.HasPending();
        }

        WindowFrameResult SettleFrame(ManualWindowFrame& manual, rhi::Swapchain& swapchain,
                                      [[maybe_unused]] GraphOverlay* overlay)
        {
#if ORIGO_SANDBOX_HAS_OVERLAY
            if (overlay)
            {
                return overlay->SettleWindow(swapchain);
            }
#endif
            return manual.Settle(swapchain);
        }

        // Frame slots and FIFO acquire pace new frames. Pending images are settled between pumps.
        ExitCode DriveWindowLoop(app::RunResult& run, platform::Win32Window& window,
                                 rhi::Device& device, rhi::Swapchain& swapchain,
                                 rhi::Extent2D lastClientExtent, bool drawTriangle,
                                 ManualWindowFrame& manual, GraphOverlay* overlay)
        {
            auto& queue = device.GetGraphicsQueue();
            rhi::OwnedGraphicsPipeline pipeline;
            std::optional<rhi::TextureFormat> pipelineFormat;
            uint64_t pipelineCreations = 0;
            uint64_t drawGeneration = 0;
            std::optional<ColorDraw> draw;
            std::optional<GraphicsShader> triangle;
            if (drawTriangle)
            {
                auto loaded = LoadDrawTriangle(device, kDrawTriangleBindings);
                if (const auto* error = std::get_if<rhi::RhiError>(&loaded))
                {
                    return PrintWindowError(run, *error);
                }
                triangle = std::get<GraphicsShader>(std::move(loaded));
            }
            bool paused = false;
            bool rebuild = false;
            bool triedSuboptimalRebuild = false;
            bool cyan = false;
            std::optional<std::chrono::steady_clock::time_point> cyanAt;
            const auto trackPresentation = [&](std::optional<rhi::PresentStatus> status)
            {
                if (!status)
                {
                    return;
                }
                if (*status == rhi::PresentStatus::OutOfDate)
                {
                    rebuild = true;
                    return;
                }
                if (!drawTriangle && !cyanAt)
                {
                    cyanAt = std::chrono::steady_clock::now() + kRedHold;
                }
                if (*status == rhi::PresentStatus::Suboptimal && !triedSuboptimalRebuild)
                {
                    // Some surfaces remain suboptimal at the same size. Retry once per size.
                    std::cout << "Suboptimal swapchain; scheduling rebuild" << std::endl;
                    rebuild = true;
                    triedSuboptimalRebuild = true;
                }
            };
            while (true)
            {
                const auto pumped = window.PumpEvents();
                if (const auto* error = std::get_if<platform::WindowError>(&pumped))
                {
                    return PrintWindowError(run, *error);
                }
                // Remember a minimize even if restore arrives in the same message pump.
                bool minimized = false;
                for (const auto& event : std::get<std::span<const platform::WindowEvent>>(pumped))
                {
                    if (std::holds_alternative<platform::WindowCloseRequested>(event))
                    {
                        std::cout << "Window close requested: WM_CLOSE" << std::endl;
                        return ExitCode::Success;
                    }
                    const auto* key = std::get_if<platform::KeyChanged>(&event);
                    if (std::holds_alternative<platform::WindowThreadQuit>(event) ||
                        (key && key->pressed && key->key == platform::Key::Escape))
                    {
                        return ExitCode::Success;
                    }
                    minimized |= std::holds_alternative<platform::WindowMinimized>(event);
#if ORIGO_SANDBOX_HAS_OVERLAY
                    if (overlay)
                    {
                        RouteOverlayInput(*overlay, event);
                    }
#endif
                }

                if (minimized)
                {
                    rebuild = true;
                    triedSuboptimalRebuild = false;
                }
                if (HasPendingFrame(manual, overlay))
                {
                    const auto frame = SettleFrame(manual, swapchain, overlay);
                    if (const auto* error = std::get_if<rhi::RhiError>(&frame))
                    {
                        return PrintWindowError(run, *error);
                    }
                    trackPresentation(std::get<std::optional<rhi::PresentStatus>>(frame));
                    if (HasPendingFrame(manual, overlay))
                    {
                        if (const auto error = window.WaitForEvents(kRetryMs))
                        {
                            return PrintWindowError(run, *error);
                        }
                    }
                    continue;
                }

                const auto measured = window.GetClientExtent();
                if (const auto* error = std::get_if<platform::WindowError>(&measured))
                {
                    return PrintWindowError(run, *error);
                }
                const auto client = std::get<platform::ClientExtent>(measured);
                const rhi::Extent2D clientExtent{client.width, client.height};
                if (clientExtent.width == 0 || clientExtent.height == 0)
                {
                    if (!paused)
                    {
                        std::cout << "Window paused: no drawable area" << std::endl;
                        paused = true;
                    }
                    if (const auto error = window.WaitForEvents())
                    {
                        return PrintWindowError(run, *error);
                    }
                    continue;
                }

                if (paused || clientExtent != lastClientExtent)
                {
                    rebuild = true;
                    triedSuboptimalRebuild = false;
                }
                if (paused)
                {
                    std::cout << "Window resumed" << std::endl;
                    paused = false;
                }
                if (rebuild)
                {
                    const auto result = swapchain.Rebuild(clientExtent);
                    if (const auto* error = std::get_if<rhi::RhiError>(&result))
                    {
                        return PrintWindowError(run, *error);
                    }
                    if (std::get<rhi::RebuildStatus>(result) == rhi::RebuildStatus::Deferred)
                    {
                        if (const auto error = window.WaitForEvents(kRetryMs))
                        {
                            return PrintWindowError(run, *error);
                        }
                        continue;
                    }
                    PrintSwapchain(swapchain.GetInfo());
                    lastClientExtent = clientExtent;
                    rebuild = false;
                }

                if (!cyan && cyanAt && std::chrono::steady_clock::now() >= *cyanAt)
                {
                    cyan = true;
                }
                if (drawTriangle)
                {
                    const auto info = swapchain.GetInfo();
                    if (drawGeneration != info.generation)
                    {
                        if (pipelineFormat != info.format)
                        {
                            auto created = triangle->Create(device, info.format);
                            if (const auto* error = std::get_if<rhi::RhiError>(&created))
                            {
                                return PrintWindowError(run, *error);
                            }
                            pipeline = std::get<rhi::OwnedGraphicsPipeline>(std::move(created));
                            pipelineFormat = info.format;
                            ++pipelineCreations;
                        }
                        drawGeneration = info.generation;
                        draw = ColorDraw{pipeline.GetHandle(), info.extent};
                        std::cout << "DrawTriangle pipeline " << pipelineCreations
                                  << " for generation " << drawGeneration << ", "
                                  << GetFormatName(info.format) << ", " << info.extent.width << 'x'
                                  << info.extent.height << std::endl;
                    }
                }
                const WindowFrameResult frame =
#if ORIGO_SANDBOX_HAS_OVERLAY
                    overlay ? WindowFrameResult{overlay->RenderWindow(swapchain)} :
#endif
                            manual.Render(queue, swapchain, cyan, draw);
                if (const auto* error = std::get_if<rhi::RhiError>(&frame))
                {
                    return PrintWindowError(run, *error);
                }
                trackPresentation(std::get<std::optional<rhi::PresentStatus>>(frame));
                if (HasPendingFrame(manual, overlay))
                {
                    if (const auto error = window.WaitForEvents(kRetryMs))
                    {
                        return PrintWindowError(run, *error);
                    }
                }
            }
        }

        ExitCode RunWindowLoop(app::RunResult& run, platform::Win32Window& window,
                               rhi::Device& device, rhi::Swapchain& swapchain,
                               rhi::Extent2D initialExtent, bool drawTriangle,
                               GraphOverlay* overlay = nullptr)
        {
            ManualWindowFrame manual;
            auto status = ExitCode::Failure;
            try
            {
                status = DriveWindowLoop(run, window, device, swapchain, initialExtent,
                                         drawTriangle, manual, overlay);
            }
            catch (const std::exception& error)
            {
                status = PrintWindowError(run, error.what());
            }

            const auto deadline = std::chrono::steady_clock::now() + kShutdownBudget;
            while (HasPendingFrame(manual, overlay))
            {
                try
                {
                    const auto result = SettleFrame(manual, swapchain, overlay);
                    if (const auto* error = std::get_if<rhi::RhiError>(&result))
                    {
                        status = PrintWindowError(run, *error);
                    }
                }
                catch (const std::exception& error)
                {
                    status = PrintWindowError(run, error.what());
                }
                if (!HasPendingFrame(manual, overlay))
                {
                    break;
                }
                if (std::chrono::steady_clock::now() >= deadline)
                {
                    std::cerr << "Sandbox shutdown timed out settling a window image" << std::endl;
                    // An unresolved image and its batch must stay owned until process exit.
                    std::_Exit(static_cast<int>(ExitCode::Failure));
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(kRetryMs));
            }
            return status;
        }

        // The swapchain lives inside this scope, so it is gone before the device shuts down.
        ExitCode RunSwapchain(app::RunResult& run, platform::Win32Window& window,
                              const WindowOptions& options, rhi::Device& device,
                              rhi::Surface& surface, rhi::Extent2D clientExtent)
        {
            auto& queue = device.GetGraphicsQueue();
            auto created = rhi::Swapchain::Create(device, queue, surface, {clientExtent});
            if (const auto* error = std::get_if<rhi::RhiError>(&created))
            {
                return PrintWindowError(run, *error);
            }
            auto& swapchain = std::get<rhi::Swapchain>(created);
            run.stage = "window loop";
            PrintSwapchain(swapchain.GetInfo());
            ExitCode status;
            if (const auto error = window.Show())
            {
                status = PrintWindowError(run, *error);
            }
#if ORIGO_SANDBOX_HAS_OVERLAY
            else if (options.graphOverlay)
            {
                try
                {
                    GraphOverlay overlay(device);
                    status = RunWindowLoop(run, window, device, swapchain, clientExtent, false,
                                           &overlay);
                }
                catch (const std::exception& error)
                {
                    status = PrintWindowError(run, error.what());
                }
            }
#endif
            else
            {
                status = RunWindowLoop(run, window, device, swapchain, clientExtent,
                                       options.drawTriangle);
            }
            if (auto error = std::move(swapchain).Shutdown())
            {
                run.cleanupFailed = true;
                if (run.error.empty())
                {
                    run.stage = "swapchain shutdown";
                }
                status = PrintWindowError(run, *error);
            }
            return status;
        }
    }

    ExitCode RunWindow(const WindowOptions& options, app::RunResult& run)
    {
        run.stage = "window";
        const auto& requestedAdapter = options.requestedAdapter;
        auto opened =
            platform::Win32Window::Create({.className = L"OrigoSandboxWindow",
                                           .title = L"Origo Sandbox",
                                           .clientExtent = {640, 360},
                                           .showWithoutActivation = options.background,
                                           .capturePointerOnPress = options.graphOverlay});
        if (const auto* error = std::get_if<platform::WindowError>(&opened))
        {
            return PrintWindowError(run, *error);
        }
        auto& window = *std::get<std::unique_ptr<platform::Win32Window>>(opened);
        const auto measured = window.GetClientExtent();
        if (const auto* error = std::get_if<platform::WindowError>(&measured))
        {
            return PrintWindowError(run, *error);
        }
        const auto client = std::get<platform::ClientExtent>(measured);
        const rhi::Extent2D clientExtent{client.width, client.height};
        std::cout << "Window initialization\nRequested adapter: "
                  << (requestedAdapter ? rhi::FormatAdapterRequest(*requestedAdapter) : "auto")
                  << '\n';
        // The instance and surface are declared before the device, so they outlive it.
        run.stage = "instance";
        auto createdInstance =
            rhi::Instance::Create({.backend = options.backend, .presentation = true});
        if (const auto* error = std::get_if<rhi::RhiError>(&createdInstance))
        {
            return PrintWindowError(run, *error);
        }
        auto& rhiInstance = std::get<rhi::Instance>(createdInstance);
        const auto native = window.GetNativeHandle();
        run.stage = "surface";
        auto createdSurface = rhi::Surface::Create(rhiInstance, {native.hwnd, native.hinstance});
        if (const auto* error = std::get_if<rhi::RhiError>(&createdSurface))
        {
            return PrintWindowError(run, *error);
        }
        auto& surface = std::get<rhi::Surface>(createdSurface);
        auto bindless = options.drawTriangle ? std::optional{kDrawTriangleBindings} : std::nullopt;
#if ORIGO_SANDBOX_HAS_OVERLAY
        if (options.graphOverlay)
        {
            bindless = kGraphOverlayBindings;
        }
#endif
        run.stage = "adapter";
        auto enumerated =
            rhiInstance.EnumerateAdapters({.surface = &surface, .bindless = bindless});
        if (const auto* error = std::get_if<rhi::RhiError>(&enumerated))
        {
            return PrintWindowError(run, *error);
        }
        auto selection = rhi::SelectAdapters(
            std::get<std::vector<rhi::AdapterCandidate>>(std::move(enumerated)), requestedAdapter);
        run.stage = "device";
        auto result = rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection,
            options.graphOverlay ? "Sandbox menu (presentation and bindless)" : "window device",
            [&](const rhi::AdapterId& adapter)
            {
                return rhiInstance.CreateDevice(adapter,
                                                {.presentation = &surface, .bindless = bindless});
            });
        PrintAdapterCandidates(selection.candidates);
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            return PrintWindowError(run, *error);
        }
        auto& device = std::get<rhi::Device>(result);
        const auto& adapter = device.GetAdapterInfo();
        run.adapter = adapter.name;
        run.backend = options.backend == rhi::BackendKind::Vulkan ? "Vulkan" : "D3D12";
        std::cout << "Selected adapter: " << adapter.name << " (" << FormatAdapterIdentity(adapter)
                  << ")\nBuild configuration: " << ORIGO_BUILD_CONFIGURATION;
        if (adapter.driver)
        {
            std::cout << "\nDriver: " << adapter.driver->name << " (" << adapter.driver->info
                      << ')';
        }
        for (const auto& detail : adapter.backendDetails)
        {
            std::cout << '\n' << detail.label << ": " << detail.value;
        }
        if (options.backend == rhi::BackendKind::D3D12)
        {
            for (const auto& detail : rhiInstance.GetBackendDetails())
            {
                std::cout << '\n' << detail.label << ": " << detail.value;
            }
        }
        std::cout << std::endl;
        run.stage = "swapchain";
        auto status = RunSwapchain(run, window, options, device, surface, clientExtent);
        run.threadQuit = window.HasThreadQuit();
        if (auto error = std::move(device).Shutdown())
        {
            run.cleanupFailed = true;
            if (run.error.empty())
            {
                run.stage = "device shutdown";
            }
            status = PrintWindowError(run, *error);
        }
        return status;
    }
}
