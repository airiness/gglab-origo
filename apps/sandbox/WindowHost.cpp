#include "WindowHost.h"

#include "ClearCapture.h"
#include "CommandLine.h"
#include "DrawTriangle.h"

#if ORIGO_SANDBOX_HAS_OVERLAY
#include "GraphOverlay.h"
#endif

#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/Surface.h>
#include <origo/rhi/Swapchain.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#if ORIGO_SANDBOX_HAS_OVERLAY
#include <windowsx.h>
#endif

#include <array>
#include <exception>
#include <iostream>
#include <limits>
#include <string_view>
#include <utility>

namespace origo::sandbox
{
    namespace
    {
        constexpr wchar_t kWindowClass[] = L"OrigoSandboxWindow";
        constexpr wchar_t kWindowTitle[] = L"Origo Sandbox";
        constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW;
        constexpr ULONGLONG kRedHoldMs = 1000;
        constexpr DWORD kRetryMs = 16;

        constexpr ClearColor kRed{1.0f, 0.0f, 0.0f, 1.0f};
        constexpr ClearColor kCyan{0.0f, 1.0f, 1.0f, 1.0f};
        constexpr uint64_t kAcquireTimeoutNs = 50'000'000;
        constexpr uint64_t kFrameWaitNs = 5'000'000'000;

        // The recorder's frames in flight. Each slot keeps the last point its frame submitted.
        struct FrameSlots
        {
            std::array<std::optional<rhi::SyncPoint>, 2> lastUse;
            uint64_t serial = 0;
        };

        enum class FrameOutcome
        {
            Presented,
            Suboptimal,
            // No image was available in time.
            Retry,
            Rebuild
        };

        struct ImageRecord
        {
            uint64_t acquisition;
            uint64_t generation;
            uint32_t index;
            uint64_t timelineValue;
        };

        struct WindowEvents
        {
            // Remember a minimize even if restore arrives in the same message pump.
            bool restoreNeedsRebuild = false;
#if ORIGO_SANDBOX_HAS_OVERLAY
            GraphOverlay* overlay = nullptr;
#endif
        };

        LRESULT CALLBACK HandleMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
        {
            if (message == WM_NCCREATE)
            {
                const auto* created = reinterpret_cast<const CREATESTRUCTW*>(lparam);
                SetWindowLongPtrW(window, GWLP_USERDATA,
                                  reinterpret_cast<LONG_PTR>(created->lpCreateParams));
            }
            auto* events =
                reinterpret_cast<WindowEvents*>(GetWindowLongPtrW(window, GWLP_USERDATA));
            if (events && message == WM_SIZE && wparam == SIZE_MINIMIZED)
            {
                events->restoreNeedsRebuild = true;
            }
#if ORIGO_SANDBOX_HAS_OVERLAY
            if (events && events->overlay)
            {
                auto& overlay = *events->overlay;
                switch (message)
                {
                case WM_MOUSEMOVE:
                {
                    TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_LEAVE, window, 0};
                    TrackMouseEvent(&tracking);
                    overlay.MousePosition(static_cast<float>(GET_X_LPARAM(lparam)),
                                          static_cast<float>(GET_Y_LPARAM(lparam)));
                    break;
                }
                case WM_MOUSELEAVE:
                    overlay.MousePosition(std::numeric_limits<float>::lowest(),
                                          std::numeric_limits<float>::lowest());
                    break;
                case WM_LBUTTONDOWN:
                    overlay.MousePosition(static_cast<float>(GET_X_LPARAM(lparam)),
                                          static_cast<float>(GET_Y_LPARAM(lparam)));
                    SetCapture(window);
                    overlay.MouseButton(true);
                    break;
                case WM_LBUTTONUP:
                    overlay.MousePosition(static_cast<float>(GET_X_LPARAM(lparam)),
                                          static_cast<float>(GET_Y_LPARAM(lparam)));
                    overlay.MouseButton(false);
                    if (GetCapture() == window)
                    {
                        ReleaseCapture();
                    }
                    break;
                case WM_CAPTURECHANGED:
                    overlay.MouseButton(false);
                    break;
                case WM_SETFOCUS:
                case WM_KILLFOCUS:
                    overlay.Focus(message == WM_SETFOCUS);
                    break;
                }
            }
#endif
            if (message == WM_CLOSE || (message == WM_KEYDOWN && wparam == VK_ESCAPE))
            {
                // Keep the HWND alive until the host has torn down its swapchain and surface.
                if (message == WM_CLOSE)
                {
                    std::cout << "Window close requested: WM_CLOSE" << std::endl;
                }
                PostQuitMessage(0);
                return 0;
            }
            return DefWindowProcW(window, message, wparam, lparam);
        }

        struct WindowOwner
        {
            HWND handle;

            ~WindowOwner() { DestroyWindow(handle); }
        };

        bool WaitForMessages(DWORD timeoutMs)
        {
            return MsgWaitForMultipleObjectsEx(0, nullptr, timeoutMs, QS_ALLINPUT,
                                               MWMO_INPUTAVAILABLE) != WAIT_FAILED;
        }

        ExitCode PrintWin32Error(std::string_view operation)
        {
            const DWORD error = GetLastError();
            std::cerr << operation << ": Win32 error " << error << '\n';
            return ExitCode::Failure;
        }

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

        bool PumpMessages()
        {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                if (message.message == WM_QUIT)
                {
                    return false;
                }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            return true;
        }

        ExitCode PrintWindowError(const rhi::RhiError& error)
        {
            std::cerr << error.operation << ": " << error.message;
            if (error.backendCode)
            {
                std::cerr << " (" << error.backendCode->text << ')';
            }
            std::cerr << '\n';
            return ExitCode::Failure;
        }

        void PrintSwapchain(const rhi::SwapchainInfo& info)
        {
            std::cout << "Swapchain generation " << info.generation << ": " << info.extent.width
                      << 'x' << info.extent.height << ", " << GetFormatName(info.format) << ", "
                      << info.imageCount << " images, "
                      << (info.presentMode == rhi::PresentMode::Mailbox ? "MAILBOX" : "FIFO")
                      << std::endl;
        }

        void PrintAcquired(const rhi::AcquiredImage& image)
        {
            std::cout << "Acquired window image: acquisition " << image.GetAcquisitionId()
                      << ", generation " << image.GetGeneration() << ", image "
                      << image.GetImageIndex() << std::endl;
        }

        ImageRecord DescribeImage(const rhi::PresentableImage& image, rhi::SyncPoint point)
        {
            return {image.GetAcquisitionId(), image.GetGeneration(), image.GetImageIndex(),
                    point.GetValue()};
        }

        void PrintPresented(const char* color, const ImageRecord& image)
        {
            std::cout << "Presented " << color << ": image " << image.index
                      << ", graphics timeline " << image.timelineValue << ", generation "
                      << image.generation << ", acquisition " << image.acquisition << std::endl;
        }

        void ReturnAcquiredFrame(rhi::Swapchain& swapchain, rhi::AcquiredImage&& image,
                                 rhi::CommandList* list = nullptr)
        {
            auto returned = list ? swapchain.CancelAcquired(std::move(image), std::move(*list))
                                 : swapchain.CancelAcquired(std::move(image));
            if (const auto* error = std::get_if<rhi::RhiError>(&returned))
            {
                PrintWindowError(*error);
            }
            else if (const auto* failed = std::get_if<rhi::CancelNotEnqueued>(&returned))
            {
                PrintWindowError(failed->error);
            }
            else if (auto* frame = std::get_if<rhi::ReturnedImage>(&returned))
            {
                auto presented = swapchain.Present(std::move(frame->image));
                if (const auto* presentError = std::get_if<rhi::RhiError>(&presented))
                {
                    PrintWindowError(*presentError);
                }
                else if (const auto* presentRejected =
                             std::get_if<rhi::PresentNotEnqueued>(&presented))
                {
                    PrintWindowError(presentRejected->error);
                }
            }
        }

        std::variant<rhi::CommandList, rhi::RhiError>
        RecordFrame(rhi::Queue& queue, rhi::AcquiredImage& image, const ClearColor& color,
                    const std::optional<ColorDraw>& draw)
        {
            auto begun = queue.Begin();
            if (auto* error = std::get_if<rhi::RhiError>(&begun))
            {
                return std::move(*error);
            }
            auto& list = std::get<rhi::CommandList>(begun);
            if (auto error = RecordWindowFrame(list, image, color, draw))
            {
                return std::move(*error);
            }
            return std::move(list);
        }

        std::variant<FrameOutcome, rhi::RhiError> RunFrame(rhi::Queue& queue,
                                                           rhi::Swapchain& swapchain,
                                                           FrameSlots& slots, bool cyan,
                                                           const std::optional<ColorDraw>& draw)
        {
            auto& slot = slots.lastUse[slots.serial % slots.lastUse.size()];
            if (slot)
            {
                const auto waited = queue.Wait(*slot, kFrameWaitNs);
                if (const auto* error = std::get_if<rhi::RhiError>(&waited))
                {
                    return *error;
                }
                if (std::get<rhi::CompletionStatus>(waited) != rhi::CompletionStatus::Completed)
                {
                    return rhi::RhiError{
                        "frame slot", "the slot's previous frame did not complete", {}};
                }
            }

            const auto generation = swapchain.GetInfo().generation;
            auto acquired = swapchain.Acquire(kAcquireTimeoutNs);
            if (auto* error = std::get_if<rhi::RhiError>(&acquired))
            {
                return std::move(*error);
            }
            if (const auto* status = std::get_if<rhi::AcquireStatus>(&acquired))
            {
                if (*status != rhi::AcquireStatus::OutOfDate)
                {
                    return FrameOutcome::Retry;
                }
                std::cout << "Acquire out of date: generation " << generation << std::endl;
                return FrameOutcome::Rebuild;
            }
            auto& image = std::get<rhi::AcquiredImage>(acquired);
            PrintAcquired(image);
            const bool suboptimal = image.IsSuboptimal();
            auto recorded = RecordFrame(queue, image, draw ? kBlack : (cyan ? kCyan : kRed), draw);
            if (auto* error = std::get_if<rhi::RhiError>(&recorded))
            {
                ReturnAcquiredFrame(swapchain, std::move(image));
                return std::move(*error);
            }
            auto submitted =
                queue.Submit(std::get<rhi::CommandList>(std::move(recorded)), std::move(image));
            if (auto* failed = std::get_if<rhi::ImageNotEnqueued>(&submitted))
            {
                ReturnAcquiredFrame(swapchain, std::move(failed->image), &failed->list);
                return std::move(failed->error);
            }
            if (auto* error = std::get_if<rhi::RhiError>(&submitted))
            {
                return std::move(*error);
            }
            auto& [point, presentable] = std::get<rhi::SubmittedImage>(submitted);
            slot = point;
            ++slots.serial;

            const auto record = DescribeImage(presentable, point);
            auto presented = swapchain.Present(std::move(presentable));
            if (auto* failed = std::get_if<rhi::PresentNotEnqueued>(&presented))
            {
                return std::move(failed->error);
            }
            if (auto* error = std::get_if<rhi::RhiError>(&presented))
            {
                return std::move(*error);
            }
            const auto status = std::get<rhi::PresentStatus>(presented);
            const char* color = draw ? "triangle" : (cyan ? "cyan" : "red");
            if (status == rhi::PresentStatus::OutOfDate)
            {
                // The presentation engine took the image back without showing it.
                std::cout << "Present out of date (" << color << "): image " << record.index
                          << ", graphics timeline " << record.timelineValue << ", generation "
                          << record.generation << ", acquisition " << record.acquisition
                          << std::endl;
                return FrameOutcome::Rebuild;
            }
            PrintPresented(color, record);
            return suboptimal || status == rhi::PresentStatus::Suboptimal ? FrameOutcome::Suboptimal
                                                                          : FrameOutcome::Presented;
        }

#if ORIGO_SANDBOX_HAS_OVERLAY
        FrameOutcome RunOverlayFrame(GraphOverlay& overlay, rhi::Swapchain& swapchain)
        {
            const auto status = overlay.RenderWindow(swapchain);
            if (!status)
            {
                return FrameOutcome::Retry;
            }
            if (*status == rhi::PresentStatus::OutOfDate)
            {
                return FrameOutcome::Rebuild;
            }
            return *status == rhi::PresentStatus::Suboptimal ? FrameOutcome::Suboptimal
                                                             : FrameOutcome::Presented;
        }
#endif

        // Frame slots and FIFO acquire pace the loop.
        ExitCode RunWindowLoop(HWND window, WindowEvents& events, rhi::Device& device,
                               rhi::Swapchain& swapchain, rhi::Extent2D lastClientExtent,
                               bool drawTriangle)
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
                    return PrintWindowError(*error);
                }
                triangle = std::get<GraphicsShader>(std::move(loaded));
            }
            FrameSlots slots;
            bool paused = false;
            bool rebuild = false;
            bool triedSuboptimalRebuild = false;
            bool cyan = false;
            ULONGLONG cyanAt = 0;
            while (PumpMessages())
            {
                RECT client{};
                if (!GetClientRect(window, &client))
                {
                    return PrintWin32Error("GetClientRect");
                }
                if (IsIconic(window) || client.right <= 0 || client.bottom <= 0)
                {
                    if (!paused)
                    {
                        std::cout << "Window paused: no drawable area" << std::endl;
                        paused = true;
                    }
                    if (!WaitForMessages(INFINITE))
                    {
                        return PrintWin32Error("MsgWaitForMultipleObjectsEx");
                    }
                    continue;
                }

                const rhi::Extent2D clientExtent{static_cast<uint32_t>(client.right),
                                                 static_cast<uint32_t>(client.bottom)};
                if (paused || events.restoreNeedsRebuild || clientExtent != lastClientExtent)
                {
                    rebuild = true;
                    triedSuboptimalRebuild = false;
                    events.restoreNeedsRebuild = false;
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
                        return PrintWindowError(*error);
                    }
                    if (std::get<rhi::RebuildStatus>(result) == rhi::RebuildStatus::Deferred)
                    {
                        if (!WaitForMessages(kRetryMs))
                        {
                            return PrintWin32Error("MsgWaitForMultipleObjectsEx");
                        }
                        continue;
                    }
                    PrintSwapchain(swapchain.GetInfo());
                    lastClientExtent = clientExtent;
                    rebuild = false;
                }

                if (!cyan && cyanAt && GetTickCount64() >= cyanAt)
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
                                return PrintWindowError(*error);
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
                const std::variant<FrameOutcome, rhi::RhiError> frame =
#if ORIGO_SANDBOX_HAS_OVERLAY
                    events.overlay ? RunOverlayFrame(*events.overlay, swapchain) :
#endif
                                   RunFrame(queue, swapchain, slots, cyan, draw);
                if (const auto* error = std::get_if<rhi::RhiError>(&frame))
                {
                    return PrintWindowError(*error);
                }
                const auto outcome = std::get<FrameOutcome>(frame);
                if (outcome == FrameOutcome::Rebuild)
                {
                    rebuild = true;
                    continue;
                }
                if (outcome == FrameOutcome::Retry)
                {
                    continue;
                }
                if (!drawTriangle && !cyanAt)
                {
                    cyanAt = GetTickCount64() + kRedHoldMs;
                }
                if (outcome == FrameOutcome::Suboptimal && !triedSuboptimalRebuild)
                {
                    // Some surfaces remain suboptimal at the same size. Retry once per size.
                    std::cout << "Suboptimal swapchain; scheduling rebuild" << std::endl;
                    rebuild = true;
                    triedSuboptimalRebuild = true;
                }
            }
            return ExitCode::Success;
        }

        // The swapchain lives inside this scope, so it is gone before the device shuts down.
        ExitCode RunSwapchain(HWND window, WindowEvents& events, const WindowOptions& options,
                              rhi::Device& device, rhi::Surface& surface,
                              rhi::Extent2D clientExtent)
        {
            auto& queue = device.GetGraphicsQueue();
            auto created = rhi::Swapchain::Create(device, queue, surface, {clientExtent});
            if (const auto* error = std::get_if<rhi::RhiError>(&created))
            {
                return PrintWindowError(*error);
            }
            auto& swapchain = std::get<rhi::Swapchain>(created);
            PrintSwapchain(swapchain.GetInfo());
            if (options.background)
            {
                // Keep the window drawable for Win32 WSI without activating it.
                if (!SetWindowPos(window, HWND_BOTTOM, 0, 0, 0, 0,
                                  SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE))
                {
                    return PrintWin32Error("SetWindowPos (background window)");
                }
            }
            else
            {
                ShowWindow(window, SW_SHOWNORMAL);
            }

            ExitCode status;
#if ORIGO_SANDBOX_HAS_OVERLAY
            if (options.graphOverlay)
            {
                try
                {
                    GraphOverlay overlay(device);
                    events.overlay = &overlay;
                    status = RunWindowLoop(window, events, device, swapchain, clientExtent, false);
                }
                catch (const std::exception& error)
                {
                    std::cerr << error.what() << '\n';
                    status = ExitCode::Failure;
                }
                events.overlay = nullptr;
            }
            else
#endif
            {
                status = RunWindowLoop(window, events, device, swapchain, clientExtent,
                                       options.drawTriangle);
            }
            if (auto error = std::move(swapchain).Shutdown())
            {
                status = PrintWindowError(*error);
            }
            return status;
        }
    }

    ExitCode RunWindow(const WindowOptions& options)
    {
        const auto& requestedAdapter = options.requestedAdapter;
        const bool showWithoutActivation = options.background;
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        WNDCLASSW windowClass{};
        windowClass.lpfnWndProc = HandleMessage;
        windowClass.hInstance = instance;
        windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
        windowClass.lpszClassName = kWindowClass;
        if (!RegisterClassW(&windowClass))
        {
            return PrintWin32Error("RegisterClassW");
        }
        RECT bounds{0, 0, 640, 360};
        if (!AdjustWindowRectEx(&bounds, kWindowStyle, FALSE, 0))
        {
            return PrintWin32Error("AdjustWindowRectEx");
        }
        WindowEvents events;
        const HWND handle = CreateWindowExW(
            showWithoutActivation ? WS_EX_NOACTIVATE : 0, kWindowClass, kWindowTitle, kWindowStyle,
            CW_USEDEFAULT, CW_USEDEFAULT, bounds.right - bounds.left, bounds.bottom - bounds.top,
            nullptr, nullptr, instance, &events);
        if (!handle)
        {
            return PrintWin32Error("CreateWindowExW");
        }
        const WindowOwner window{handle};
        RECT client{};
        if (!GetClientRect(window.handle, &client))
        {
            return PrintWin32Error("GetClientRect");
        }
        const rhi::Extent2D clientExtent{static_cast<uint32_t>(client.right),
                                         static_cast<uint32_t>(client.bottom)};
        std::cout << "Window initialization\nRequested adapter: "
                  << (requestedAdapter ? rhi::FormatAdapterRequest(*requestedAdapter) : "auto")
                  << '\n';
        // The instance and surface are declared before the device, so they outlive it.
        auto createdInstance =
            rhi::Instance::Create({.backend = options.backend, .presentation = true});
        if (const auto* error = std::get_if<rhi::RhiError>(&createdInstance))
        {
            return PrintWindowError(*error);
        }
        auto& rhiInstance = std::get<rhi::Instance>(createdInstance);
        auto createdSurface = rhi::Surface::Create(rhiInstance, {window.handle, instance});
        if (const auto* error = std::get_if<rhi::RhiError>(&createdSurface))
        {
            return PrintWindowError(*error);
        }
        auto& surface = std::get<rhi::Surface>(createdSurface);
        auto bindless = options.drawTriangle ? std::optional{kDrawTriangleBindings} : std::nullopt;
#if ORIGO_SANDBOX_HAS_OVERLAY
        if (options.graphOverlay)
        {
            bindless = kGraphOverlayBindings;
        }
#endif
        auto enumerated =
            rhiInstance.EnumerateAdapters({.surface = &surface, .bindless = bindless});
        if (const auto* error = std::get_if<rhi::RhiError>(&enumerated))
        {
            return PrintWindowError(*error);
        }
        auto selection = rhi::SelectAdapters(
            std::get<std::vector<rhi::AdapterCandidate>>(std::move(enumerated)), requestedAdapter);
        auto result = rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection,
            options.graphOverlay ? "Sandbox menu (presentation and bindless)" : "window device",
            [&](const rhi::AdapterId& adapter)
            {
                return rhiInstance.CreateDevice(adapter,
                                                {.presentation = &surface, .bindless = bindless});
            });
        for (const auto& candidate : selection.candidates)
        {
            std::cout << "Candidate: " << FormatAdapterIdentity(candidate.adapter) << " ("
                      << candidate.adapter.name << ")\n";
            for (const auto& reason : candidate.rejectionReasons)
            {
                std::cout << "  Rejected: " << reason << '\n';
            }
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            return PrintWindowError(*error);
        }
        auto& device = std::get<rhi::Device>(result);
        const auto& adapter = device.GetAdapterInfo();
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
        auto status = RunSwapchain(window.handle, events, options, device, surface, clientExtent);
        if (auto error = std::move(device).Shutdown())
        {
            status = PrintWindowError(*error);
        }
        return status;
    }
}
