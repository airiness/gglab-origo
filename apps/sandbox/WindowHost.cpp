#include "WindowHost.h"

#include "ClearCapture.h"

#include <origo/rhi/WindowDevice.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <iostream>
#include <string_view>

namespace origo::sandbox
{
    namespace
    {
        constexpr wchar_t kWindowClass[] = L"OrigoSandboxWindow";
        constexpr wchar_t kWindowTitle[] = L"Origo Step 0 - Window Clear";
        constexpr DWORD kWindowStyle = WS_CAPTION | WS_SYSMENU;
        constexpr DWORD kRedHoldMs = 1000;
        constexpr ClearColor kRed{1.0f, 0.0f, 0.0f, 1.0f};
        constexpr ClearColor kCyan{0.0f, 1.0f, 1.0f, 1.0f};

        LRESULT CALLBACK HandleMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
        {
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

        enum class WindowWait
        {
            Closed,
            Elapsed,
            Failed
        };

        WindowWait WaitForWindow(DWORD durationMs)
        {
            const auto deadline = GetTickCount64() + durationMs;
            for (;;)
            {
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                {
                    if (message.message == WM_QUIT)
                    {
                        return WindowWait::Closed;
                    }
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                DWORD remaining = INFINITE;
                if (durationMs != INFINITE)
                {
                    const auto now = GetTickCount64();
                    if (now >= deadline)
                    {
                        return WindowWait::Elapsed;
                    }
                    remaining = static_cast<DWORD>(deadline - now);
                }
                const auto wait = MsgWaitForMultipleObjectsEx(0, nullptr, remaining, QS_ALLINPUT,
                                                              MWMO_INPUTAVAILABLE);
                if (wait == WAIT_FAILED)
                {
                    return WindowWait::Failed;
                }
            }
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

        int ShowColor(HWND window, rhi::WindowDevice& device, const ClearColor& color,
                      std::string_view label)
        {
            RECT client{};
            if (!GetClientRect(window, &client))
            {
                return PrintWin32Error("GetClientRect");
            }
            if (IsIconic(window) || client.right <= 0 || client.bottom <= 0)
            {
                std::cerr << "Cannot present to a minimized or empty window.\n";
                return 1;
            }
            const auto result = device.ClearAndPresent(color);
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                return PrintWindowError(*error);
            }
            const auto& frame = std::get<rhi::WindowFrame>(result);
            std::cout << "Presented " << label << ": image " << frame.imageIndex
                      << ", graphics timeline " << frame.graphicsTimelineValue;
            if (frame.suboptimal)
            {
                std::cout << " (suboptimal swapchain; recreation not implemented)";
            }
            std::cout << std::endl;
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
        const HWND handle =
            CreateWindowExW(0, kWindowClass, kWindowTitle, kWindowStyle, CW_USEDEFAULT,
                            CW_USEDEFAULT, bounds.right - bounds.left, bounds.bottom - bounds.top,
                            nullptr, nullptr, instance, nullptr);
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
                  << "\nSwapchain: " << swapchain.extent.width << 'x' << swapchain.extent.height
                  << ", " << swapchain.format << ", " << swapchain.imageCount << " images, FIFO\n";
        ShowWindow(window.handle, SW_SHOWNORMAL);
        if (WaitForWindow(0) == WindowWait::Closed)
        {
            return 0;
        }
        if (const auto status = ShowColor(window.handle, device, kRed, "red"); status != 0)
        {
            return status;
        }
        const auto next = WaitForWindow(kRedHoldMs);
        if (next == WindowWait::Failed)
        {
            return PrintWin32Error("MsgWaitForMultipleObjectsEx");
        }
        if (next == WindowWait::Closed)
        {
            return 0;
        }
        if (const auto status = ShowColor(window.handle, device, kCyan, "cyan"); status != 0)
        {
            return status;
        }
        return WaitForWindow(INFINITE) == WindowWait::Failed
                   ? PrintWin32Error("MsgWaitForMultipleObjectsEx")
                   : 0;
    }
}
