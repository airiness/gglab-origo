#pragma once

#include <origo/platform/WindowEvent.h>

#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

namespace origo::platform
{
    struct WindowError
    {
        std::string_view operation;
        uint32_t nativeCode;
    };

    struct Win32WindowDesc
    {
        const wchar_t* className;
        const wchar_t* title;
        ClientExtent clientExtent;
        bool showWithoutActivation = false;
        bool capturePointerOnPress = true;
        // Prefer a per-window timer for finite waits when supported by the platform.
        bool preciseEventWait = false;
    };

    struct NativeWindowHandle
    {
        void* hwnd;
        void* hinstance;
    };

    // Create, pump and destroy the window on the same thread. Create starts it hidden.
    class Win32Window
    {
    public:
        [[nodiscard]] static std::variant<std::unique_ptr<Win32Window>, WindowError>
        Create(const Win32WindowDesc& desc);
        ~Win32Window();

        Win32Window(const Win32Window&) = delete;
        Win32Window& operator=(const Win32Window&) = delete;

        [[nodiscard]] std::optional<WindowError> Show();
        [[nodiscard]] std::variant<WindowPlacement, WindowError> GetPlacement() const;
        [[nodiscard]] std::optional<WindowError> RestorePlacement(const WindowPlacement& placement);
        [[nodiscard]] static bool ConsumeThreadQuit();
        [[nodiscard]] NativeWindowHandle GetNativeHandle() const;
        // Reports zero area while minimized.
        [[nodiscard]] std::variant<ClientExtent, WindowError> GetClientExtent() const;
        // Dispatches this thread's Win32 messages and delivers this window's events in order.
        // The span remains valid until the next pump. A close request keeps the handle alive.
        [[nodiscard]] std::variant<std::span<const WindowEvent>, WindowError> PumpEvents();
        // Sticky even if the same pump delivered an earlier close request.
        [[nodiscard]] bool HasThreadQuit() const;
        // Returns for queued input or when the optional timeout in milliseconds expires.
        [[nodiscard]] std::optional<WindowError>
        WaitForEvents(std::optional<uint32_t> timeoutMs = {});
        // Preserve fractional milliseconds for the timer. An empty timeout waits indefinitely.
        [[nodiscard]] std::optional<WindowError>
        WaitForEventsWithTimeout(std::optional<std::chrono::nanoseconds> timeout);

    private:
        struct Impl;
        explicit Win32Window(std::unique_ptr<Impl> impl);

        std::unique_ptr<Impl> m_Impl;
    };
}
