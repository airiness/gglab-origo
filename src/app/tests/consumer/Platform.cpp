#include <origo/platform/Win32Window.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <array>
#include <iostream>
#include <string_view>

namespace
{
    using namespace origo::platform;

    // Count observed down edges in order. A release in the same batch must not hide a press.
    struct Input
    {
        bool focused = true;
        bool held = false;
        int presses = 0;

        void Consume(std::span<const WindowEvent> events)
        {
            for (const auto& event : events)
            {
                if (const auto* focus = std::get_if<FocusChanged>(&event))
                {
                    focused = focus->focused;
                    if (!focused)
                    {
                        held = false;
                    }
                }
                else if (const auto* key = std::get_if<KeyChanged>(&event);
                         focused && key && key->key == Key::Enter)
                {
                    if (key->pressed && !held)
                    {
                        ++presses;
                    }
                    held = key->pressed;
                }
            }
        }
    };

    bool CheckBatch()
    {
        Input input;
        constexpr KeyChanged down{Key::Enter, true};
        constexpr KeyChanged up{Key::Enter, false};
        const std::array<WindowEvent, 3> first{down, down, FocusChanged{false}};
        input.Consume(first);
        if (input.focused || input.held || input.presses != 1)
        {
            return false;
        }
        const std::array<WindowEvent, 5> resumed{down, up, FocusChanged{true}, down, up};
        input.Consume(resumed);
        input.Consume({});
        return input.focused && !input.held && input.presses == 2;
    }

    bool CheckWindow()
    {
        auto result = Win32Window::Create({L"OrigoEventConsumer", L"Input", {64, 64}});
        auto* window = std::get_if<std::unique_ptr<Win32Window>>(&result);
        if (!window)
        {
            return false;
        }
        const auto handle = static_cast<HWND>((*window)->GetNativeHandle().hwnd);
        constexpr LPARAM kPreviouslyDown = 1L << 30;
        if (!PostMessageW(handle, WM_KILLFOCUS, 0, 0) || !PostMessageW(handle, WM_SETFOCUS, 0, 0) ||
            !PostMessageW(handle, WM_KEYDOWN, VK_RETURN, 1) ||
            !PostMessageW(handle, WM_KEYDOWN, VK_RETURN, kPreviouslyDown | 1) ||
            !PostMessageW(handle, WM_KEYUP, VK_RETURN, kPreviouslyDown | 1))
        {
            return false;
        }
        Input input;
        auto batch = (*window)->PumpEvents();
        const auto* events = std::get_if<std::span<const WindowEvent>>(&batch);
        if (!events)
        {
            return false;
        }
        int transitions = 0;
        int focusChanges = 0;
        for (const auto& event : *events)
        {
            if (const auto* focus = std::get_if<FocusChanged>(&event))
            {
                if (focus->focused != (focusChanges == 1))
                {
                    return false;
                }
                ++focusChanges;
            }
            if (const auto* key = std::get_if<KeyChanged>(&event))
            {
                if (focusChanges != 2 || key->key != Key::Enter ||
                    key->pressed != (transitions == 0))
                {
                    return false;
                }
                ++transitions;
            }
        }
        input.Consume(*events);
        return transitions == 2 && input.focused && !input.held && input.presses == 1;
    }
}

int main(int argc, char** argv)
{
    if (!CheckBatch())
    {
        std::cerr << "Unexpected ordered key transitions\n";
        return 1;
    }
    if (argc == 1)
    {
        return 0;
    }
    return argc == 2 && std::string_view(argv[1]) == "--window" && CheckWindow() ? 0 : 1;
}
