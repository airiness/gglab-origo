#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

namespace origo::platform
{
    struct ClientExtent
    {
        uint32_t width;
        uint32_t height;
    };

    struct Win32WindowDesc
    {
        const wchar_t* className;
        const wchar_t* title;
        ClientExtent clientExtent;
        bool showWithoutActivation = false;
        bool capturePointerOnPress = true;
    };

    struct NativeWindowHandle
    {
        void* hwnd;
        void* hinstance;
    };

    struct WindowError
    {
        std::string_view operation;
        uint32_t nativeCode;
    };

    struct WindowCloseRequested
    {
    };
    struct WindowThreadQuit
    {
    };
    struct WindowMinimized
    {
    };

    struct FocusChanged
    {
        bool focused;
    };

    struct PointerMoved
    {
        int32_t x;
        int32_t y;
    };

    struct PointerScrolled
    {
        // One unit per wheel detent, positive to the right and up.
        float deltaX;
        float deltaY;
        // Client coordinates carried by the wheel message, not the last pointer move.
        int32_t x;
        int32_t y;
    };

    struct PointerLeft
    {
    };
    struct PointerCaptureLost
    {
    };

    enum class PointerButton
    {
        Left,
        Middle,
        Right
    };

    struct PointerButtonChanged
    {
        PointerButton button;
        bool pressed;
        int32_t x;
        int32_t y;
    };

    // Values use Win32 virtual-key codes, including codes without a named enumerator.
    enum class Win32Key : uint16_t
    {
        Escape = 0x1b
    };

    struct KeyChanged
    {
        Win32Key key;
        uint8_t scanCode;
        bool extended;
        bool pressed;
    };

    struct TextInput
    {
        // Unicode windows deliver a surrogate pair as two successive events.
        char16_t codeUnit;
    };

    using WindowEvent =
        std::variant<WindowCloseRequested, WindowThreadQuit, WindowMinimized, FocusChanged,
                     PointerMoved, PointerScrolled, PointerLeft, PointerCaptureLost,
                     PointerButtonChanged, KeyChanged, TextInput>;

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
        [[nodiscard]] NativeWindowHandle GetNativeHandle() const;
        // Reports zero area while minimized.
        [[nodiscard]] std::variant<ClientExtent, WindowError> GetClientExtent() const;
        // Dispatches this thread's Win32 messages and delivers this window's events in order.
        // The span remains valid until the next pump. A close request keeps the handle alive.
        [[nodiscard]] std::variant<std::span<const WindowEvent>, WindowError> PumpEvents();
        // Returns for queued input or when the optional timeout in milliseconds expires.
        [[nodiscard]] std::optional<WindowError>
        WaitForEvents(std::optional<uint32_t> timeoutMs = {});

    private:
        struct Impl;
        explicit Win32Window(std::unique_ptr<Impl> impl);

        std::unique_ptr<Impl> m_Impl;
    };
}
