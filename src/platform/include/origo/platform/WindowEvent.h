#pragma once

#include <cstdint>
#include <variant>

namespace origo::platform
{
    struct ClientExtent
    {
        uint32_t width;
        uint32_t height;
    };

    // The normal outer bounds in platform workspace coordinates, valid during this session.
    struct WindowPlacement
    {
        int32_t left;
        int32_t top;
        int32_t right;
        int32_t bottom;
        bool maximized;

        bool operator==(const WindowPlacement&) const = default;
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

    enum class Key
    {
        Unknown,
        Backspace,
        Tab,
        Enter,
        Escape,
        Space,
        End,
        Home,
        Left,
        Up,
        Right,
        Down,
        Delete,
        Shift,
        Control,
        Alt,
        A,
        C,
        V,
        X,
        Y,
        Z
    };

    struct KeyChanged
    {
        Key key;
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
}
