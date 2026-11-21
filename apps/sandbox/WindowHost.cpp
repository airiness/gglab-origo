#include "WindowHost.h"

#include "CommandLine.h"
#include "WindowHostSupport.h"

#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/Surface.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <iostream>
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

        struct WindowEvents
        {
            // Remember a minimize even if restore arrives in the same message pump.
            bool restoreNeedsRebuild = false;
        };

        LRESULT CALLBACK HandleMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
        {
            if (message == WM_NCCREATE)
            {
                const auto* created = reinterpret_cast<const CREATESTRUCTW*>(lparam);
                SetWindowLongPtrW(window, GWLP_USERDATA,
                                  reinterpret_cast<LONG_PTR>(created->lpCreateParams));
            }
            if (message == WM_SIZE && wparam == SIZE_MINIMIZED)
            {
                auto* events =
                    reinterpret_cast<WindowEvents*>(GetWindowLongPtrW(window, GWLP_USERDATA));
                if (events)
                {
                    events->restoreNeedsRebuild = true;
                }
            }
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
            }
            return "unknown format";
        }

        const char* GetPresentStatusName(rhi::PresentStatus status)
        {
            switch (status)
            {
            case rhi::PresentStatus::Presented:
                return "accepted";
            case rhi::PresentStatus::Suboptimal:
                return "suboptimal";
            case rhi::PresentStatus::OutOfDate:
                return "out of date";
            }
            return "unknown";
        }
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
            std::cerr << " (VkResult " << *error.backendCode << ')';
        }
        std::cerr << '\n';
        return ExitCode::Failure;
    }

    void PrintSwapchain(const rhi::SwapchainInfo& info)
    {
        std::cout << "Swapchain generation " << info.generation << ": " << info.extent.width << 'x'
                  << info.extent.height << ", " << GetFormatName(info.format) << ", "
                  << info.imageCount << " images, "
                  << (info.presentMode == rhi::PresentMode::Mailbox ? "MAILBOX" : "FIFO")
                  << std::endl;
    }

    void PrintAcquired(const rhi::AcquiredImage& image)
    {
        std::cout << "Acquired window image: acquisition " << image.GetAcquisitionId()
                  << ", generation " << image.GetGeneration() << ", image " << image.GetImageIndex()
                  << std::endl;
    }

    ImageRecord DescribeImage(const rhi::PresentableImage& image, rhi::SyncPoint point)
    {
        return {image.GetAcquisitionId(), image.GetGeneration(), image.GetImageIndex(),
                point.GetValue()};
    }

    void PrintPresented(const char* color, const ImageRecord& image)
    {
        std::cout << "Presented " << color << ": image " << image.index << ", graphics timeline "
                  << image.timelineValue << ", generation " << image.generation << ", acquisition "
                  << image.acquisition << std::endl;
    }

    void PrintReturned(const ImageRecord& image, rhi::PresentStatus status)
    {
        std::cout << "cleanup: acquisition " << image.acquisition << ", generation "
                  << image.generation << ", image " << image.index << ", graphics timeline "
                  << image.timelineValue << ", present " << GetPresentStatusName(status)
                  << std::endl;
    }

    bool IsUsageError(const rhi::RhiError* error)
    {
        return error && error->kind == rhi::RhiErrorKind::InvalidUsage;
    }

    std::variant<rhi::CommandList, rhi::RhiError>
    RecordFrame(rhi::Queue& queue, rhi::AcquiredImage& image, const ClearColor& color)
    {
        auto begun = queue.Begin();
        if (auto* error = std::get_if<rhi::RhiError>(&begun))
        {
            return std::move(*error);
        }
        auto& list = std::get<rhi::CommandList>(begun);
        if (auto error = RecordClear(list, image.GetTexture(), rhi::ImageLayout::Undefined,
                                     rhi::ImageLayout::Present, color))
        {
            return std::move(*error);
        }
        return std::move(list);
    }

    std::variant<FrameOutcome, rhi::RhiError> RunFrame(rhi::Queue& queue, rhi::Swapchain& swapchain,
                                                       FrameSlots& slots, bool cyan)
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
        auto recorded = RecordFrame(queue, image, cyan ? kCyan : kRed);
        if (auto* error = std::get_if<rhi::RhiError>(&recorded))
        {
            return std::move(*error);
        }
        auto submitted =
            queue.Submit(std::get<rhi::CommandList>(std::move(recorded)), std::move(image));
        if (auto* failed = std::get_if<rhi::ImageNotEnqueued>(&submitted))
        {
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
        const char* color = cyan ? "cyan" : "red";
        if (status == rhi::PresentStatus::OutOfDate)
        {
            // The presentation engine took the image back without showing it.
            std::cout << "Present out of date (" << color << "): image " << record.index
                      << ", graphics timeline " << record.timelineValue << ", generation "
                      << record.generation << ", acquisition " << record.acquisition << std::endl;
            return FrameOutcome::Rebuild;
        }
        PrintPresented(color, record);
        return suboptimal || status == rhi::PresentStatus::Suboptimal ? FrameOutcome::Suboptimal
                                                                      : FrameOutcome::Presented;
    }

    namespace
    {
        // Renders continuously. The frame slots and the FIFO acquire pace the loop.
        ExitCode RunWindowLoop(HWND window, WindowEvents& events, rhi::Queue& queue,
                               rhi::Swapchain& swapchain, rhi::Extent2D lastClientExtent,
                               bool exitAfterCyan)
        {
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
                const auto frame = RunFrame(queue, swapchain, slots, cyan);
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
                if (!cyanAt)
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
                if (exitAfterCyan && cyan && !rebuild)
                {
                    return ExitCode::Success;
                }
            }
            return ExitCode::Success;
        }

        // The swapchain lives inside this scope, so it is gone before the device shuts down.
        ExitCode RunSwapchain(HWND window, WindowEvents& events, bool showWithoutActivation,
                              rhi::Device& device, rhi::Surface& surface,
                              rhi::Extent2D clientExtent, const WindowOptions& options,
                              const WindowScript& script)
        {
            auto& queue = device.GetGraphicsQueue();
            auto created =
                rhi::Swapchain::Create(device, queue, surface, {clientExtent, options.presentMode});
            if (const auto* error = std::get_if<rhi::RhiError>(&created))
            {
                return PrintWindowError(*error);
            }
            auto& swapchain = std::get<rhi::Swapchain>(created);
            PrintSwapchain(swapchain.GetInfo());
            if (showWithoutActivation)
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

            WindowContext context{queue, swapchain, clientExtent};
            const auto scripted =
                script ? script(context)
                       : WindowScriptResult{ExitCode::Success, WindowLoopMode::Interactive};
            auto status = scripted.status;
            if (status == ExitCode::Success && scripted.loopMode != WindowLoopMode::Skip)
            {
                status = RunWindowLoop(window, events, queue, swapchain, clientExtent,
                                       scripted.loopMode == WindowLoopMode::ExitAfterCyan);
            }
            if (auto error = std::move(swapchain).Shutdown())
            {
                status = PrintWindowError(*error);
            }
            return status;
        }
    }

    ExitCode RunWindow(const WindowOptions& options, const WindowScript& script)
    {
        const auto& requestedAdapter = options.requestedAdapter;
        const bool showWithoutActivation = options.background || static_cast<bool>(script);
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
                  << (requestedAdapter ? FormatUuid(*requestedAdapter) : "auto") << '\n';
        // The instance and surface are declared before the device, so they outlive it.
        auto createdInstance = rhi::Instance::Create({.presentation = true});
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
        auto enumerated = rhiInstance.EnumerateAdapters({.surface = &surface});
        if (const auto* error = std::get_if<rhi::RhiError>(&enumerated))
        {
            return PrintWindowError(*error);
        }
        auto selection = rhi::SelectAdapters(
            std::get<std::vector<rhi::AdapterCandidate>>(std::move(enumerated)), requestedAdapter);
        auto result = rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection, "window device",
            [&](const rhi::AdapterId& adapter)
            {
                return rhiInstance.CreateDevice(
                    adapter, {.presentation = &surface, .faultTest = options.faultTest});
            });
        for (const auto& candidate : selection.candidates)
        {
            std::cout << "Candidate: " << FormatUuid(candidate.adapter.deviceUuid) << " ("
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
        std::cout << "Selected adapter: " << adapter.name << " (" << FormatUuid(adapter.deviceUuid)
                  << ")\nBuild configuration: " << ORIGO_BUILD_CONFIGURATION
                  << "\nVulkan API: " << FormatVersion(adapter.apiVersion);
        if (adapter.driver)
        {
            std::cout << "\nDriver: " << adapter.driver->name << " (" << adapter.driver->info
                      << ')';
        }
        for (const auto& detail : adapter.backendDetails)
        {
            std::cout << '\n' << detail.label << ": " << detail.value;
        }
        std::cout << std::endl;
        auto status = RunSwapchain(window.handle, events, showWithoutActivation, device, surface,
                                   clientExtent, options, script);
        if (auto error = std::move(device).Shutdown())
        {
            status = PrintWindowError(*error);
        }
        return status;
    }
}
