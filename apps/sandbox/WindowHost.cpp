#include "WindowHost.h"

#include "ClearCapture.h"

#include <origo/rhi/WindowDevice.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <iostream>
#include <string_view>

namespace origo::sandbox
{
    namespace
    {
        constexpr wchar_t kWindowClass[] = L"OrigoSandboxWindow";
        constexpr wchar_t kWindowTitle[] = L"Origo Step 0 - Window Clear";
        constexpr DWORD kWindowStyle = WS_OVERLAPPEDWINDOW;
        constexpr DWORD kRedHoldMs = 1000;
        constexpr DWORD kRetryMs = 16;
        constexpr ClearColor kRed{1.0f, 0.0f, 0.0f, 1.0f};
        constexpr ClearColor kCyan{0.0f, 1.0f, 1.0f, 1.0f};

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

        bool WaitForMessages(DWORD timeoutMs)
        {
            return MsgWaitForMultipleObjectsEx(0, nullptr, timeoutMs, QS_ALLINPUT,
                                               MWMO_INPUTAVAILABLE) != WAIT_FAILED;
        }

        int PrintWin32Error(std::string_view operation)
        {
            const DWORD error = GetLastError();
            std::cerr << operation << ": Win32 error " << error << '\n';
            return 1;
        }

        int PrintWindowError(const rhi::RhiError& error)
        {
            std::cerr << error.operation << ": " << error.message;
            if (error.backendCode)
            {
                std::cerr << " (VkResult " << *error.backendCode << ')';
            }
            std::cerr << '\n';
            return 1;
        }

        void PrintSwapchain(rhi::SwapchainInfo info)
        {
            std::cout << "Swapchain generation " << info.generation << ": " << info.extent.width
                      << 'x' << info.extent.height << ", " << info.format << ", " << info.imageCount
                      << " images, FIFO; " << info.retiredGenerationCount
                      << " old generations pending" << std::endl;
        }

        int RunWindowLoop(HWND window, WindowEvents& events, rhi::WindowDevice& device,
                          rhi::WindowExtent lastClientExtent)
        {
            bool paused = false;
            bool rebuild = false;
            bool triedSuboptimalRebuild = false;
            bool redraw = true;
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

                const rhi::WindowExtent clientExtent{static_cast<uint32_t>(client.right),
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
                    const auto result = device.RebuildSwapchain(clientExtent);
                    if (const auto* error = std::get_if<rhi::RhiError>(&result))
                    {
                        return PrintWindowError(*error);
                    }
                    if (std::get<rhi::SwapchainRebuildStatus>(result) ==
                        rhi::SwapchainRebuildStatus::Deferred)
                    {
                        if (!WaitForMessages(kRetryMs))
                        {
                            return PrintWin32Error("MsgWaitForMultipleObjectsEx");
                        }
                        continue;
                    }
                    PrintSwapchain(device.GetSwapchainInfo());
                    lastClientExtent = clientExtent;
                    redraw = true;
                    rebuild = false;
                }

                if (!cyan && cyanAt && GetTickCount64() >= cyanAt)
                {
                    cyan = true;
                    redraw = true;
                }
                const auto before = device.GetSwapchainInfo();
                if (redraw || before.retiredGenerationCount != 0)
                {
                    const auto result = device.ClearAndPresent(cyan ? kCyan : kRed);
                    if (const auto* error = std::get_if<rhi::RhiError>(&result))
                    {
                        return PrintWindowError(*error);
                    }
                    const auto& frame = std::get<rhi::WindowFrame>(result);
                    if (frame.status == rhi::WindowFrameStatus::Retry)
                    {
                        redraw = true;
                    }
                    else if (frame.status == rhi::WindowFrameStatus::OutOfDate)
                    {
                        if (frame.graphicsTimelineValue)
                        {
                            std::cout << "Present out of date: generation " << before.generation
                                      << ", image " << frame.imageIndex
                                      << ", submitted graphics timeline "
                                      << frame.graphicsTimelineValue << std::endl;
                        }
                        else
                        {
                            std::cout << "Acquire out of date: generation " << before.generation
                                      << std::endl;
                        }
                        rebuild = true;
                    }
                    else
                    {
                        std::cout << "Presented " << (cyan ? "cyan" : "red") << ": image "
                                  << frame.imageIndex << ", graphics timeline "
                                  << frame.graphicsTimelineValue << ", generation "
                                  << before.generation << std::endl;
                        if (!cyanAt)
                        {
                            cyanAt = GetTickCount64() + kRedHoldMs;
                        }
                        redraw = false;
                        if (frame.status == rhi::WindowFrameStatus::Suboptimal &&
                            !triedSuboptimalRebuild)
                        {
                            // Some surfaces remain suboptimal at the same size. Retry once per size.
                            std::cout << "Suboptimal swapchain; scheduling rebuild" << std::endl;
                            rebuild = true;
                            triedSuboptimalRebuild = true;
                        }
                    }
                }

                const auto pending = device.GetSwapchainInfo().retiredGenerationCount;
                if (pending < before.retiredGenerationCount)
                {
                    std::cout << "Released " << before.retiredGenerationCount - pending
                              << " old swapchain generations; " << pending << " pending"
                              << std::endl;
                }
                DWORD wait = rebuild || redraw || pending ? kRetryMs : INFINITE;
                if (!cyan && cyanAt)
                {
                    const auto now = GetTickCount64();
                    const auto remaining = now < cyanAt ? static_cast<DWORD>(cyanAt - now) : 0;
                    wait = std::min(wait, remaining);
                }
                if (!WaitForMessages(wait))
                {
                    return PrintWin32Error("MsgWaitForMultipleObjectsEx");
                }
            }
            return 0;
        }
    }

    int RunWindow(std::optional<rhi::AdapterUuid> requestedAdapter)
    {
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
        const HWND handle =
            CreateWindowExW(0, kWindowClass, kWindowTitle, kWindowStyle, CW_USEDEFAULT,
                            CW_USEDEFAULT, bounds.right - bounds.left, bounds.bottom - bounds.top,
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
        const rhi::WindowExtent clientExtent{static_cast<uint32_t>(client.right),
                                             static_cast<uint32_t>(client.bottom)};
        auto result =
            rhi::WindowDevice::Create({window.handle, instance}, clientExtent, requestedAdapter);
        std::cout << "Step 0 window initialization\nRequested adapter: "
                  << (requestedAdapter ? FormatUuid(*requestedAdapter) : "auto") << '\n';
        for (const auto& candidate : result.candidates)
        {
            std::cout << "Candidate: " << FormatUuid(candidate.adapter.deviceUuid) << " ("
                      << candidate.adapter.name << ")\n";
            for (const auto& reason : candidate.rejectionReasons)
            {
                std::cout << "  Rejected: " << reason << '\n';
            }
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&result.outcome))
        {
            return PrintWindowError(*error);
        }
        auto& device = std::get<rhi::WindowDevice>(result.outcome);
        const auto& adapter = device.GetAdapterInfo();
        const auto swapchain = device.GetSwapchainInfo();
        std::cout << "Selected adapter: " << adapter.name << " (" << FormatUuid(adapter.deviceUuid)
                  << ")\nGraphics/present queue family: " << *adapter.graphicsQueueFamilyIndex
                  << "\nSwapchain retirement: ";
        if (swapchain.presentFenceExtension.empty())
        {
            std::cout << "base WSI (reacquire fence; device idle at shutdown)\n";
        }
        else
        {
            std::cout << swapchain.presentFenceExtension << " present fences\n";
        }
        PrintSwapchain(swapchain);
        ShowWindow(window.handle, SW_SHOWNORMAL);
        return RunWindowLoop(window.handle, events, device, clientExtent);
    }
}
