#pragma once

#include <origo/platform/WindowEvent.h>
#include <origo/rhi/Surface.h>

#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <variant>

namespace origo::app
{
    struct WindowDesc
    {
        const wchar_t* id;
        const wchar_t* title;
        platform::ClientExtent clientExtent;
        bool showWithoutActivation = false;
        bool capturePointerOnPress = true;
        // Prefer a per-window timer for finite waits when supported by the platform.
        bool preciseEventWait = false;
    };

    // Main-thread owner. Window operations throw on platform errors. Create hidden so the
    // caller can finish device setup before showing the window.
    class Window
    {
    public:
        explicit Window(const WindowDesc& desc);
        ~Window();

        Window(const Window&) = delete;
        Window& operator=(const Window&) = delete;

        // The caller owns the surface and must release it before the instance and window.
        [[nodiscard]] std::variant<rhi::Surface, rhi::RhiError>
        CreateSurface(rhi::Instance& instance) const;
        // Restore while hidden, before querying the initial swapchain extent.
        void RestorePlacement(const platform::WindowPlacement& placement);
        [[nodiscard]] platform::WindowPlacement GetPlacement() const;
        void Show();
        [[nodiscard]] platform::ClientExtent GetClientExtent() const;
        // A close request leaves the window alive. Events are valid until the next pump.
        [[nodiscard]] std::span<const platform::WindowEvent> PumpEvents();
        // A quit consumed by any pump in this window's lifetime survives early event-loop exits.
        [[nodiscard]] bool HasThreadQuit() const;
        // Between windows there is no pump to consume a quit posted during teardown.
        [[nodiscard]] static bool ConsumeThreadQuit();
        void WaitForEvents(std::optional<uint32_t> timeoutMs = {});
        // Preserve fractional milliseconds for precise waits. An empty timeout waits indefinitely.
        void WaitForEventsWithTimeout(std::optional<std::chrono::nanoseconds> timeout);

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
