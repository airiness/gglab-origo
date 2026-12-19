#include <origo/app/ImGuiInput.h>
#include <origo/devtools/ImGuiInput.h>

#include <cfloat>

namespace origo::app
{
    namespace
    {
        ImGuiKey TranslateKey(platform::Key key)
        {
            switch (key)
            {
            case platform::Key::Backspace:
                return ImGuiKey_Backspace;
            case platform::Key::Tab:
                return ImGuiKey_Tab;
            case platform::Key::Enter:
                return ImGuiKey_Enter;
            case platform::Key::Escape:
                return ImGuiKey_Escape;
            case platform::Key::Space:
                return ImGuiKey_Space;
            case platform::Key::End:
                return ImGuiKey_End;
            case platform::Key::Home:
                return ImGuiKey_Home;
            case platform::Key::Left:
                return ImGuiKey_LeftArrow;
            case platform::Key::Up:
                return ImGuiKey_UpArrow;
            case platform::Key::Right:
                return ImGuiKey_RightArrow;
            case platform::Key::Down:
                return ImGuiKey_DownArrow;
            case platform::Key::Delete:
                return ImGuiKey_Delete;
            case platform::Key::A:
                return ImGuiKey_A;
            case platform::Key::C:
                return ImGuiKey_C;
            case platform::Key::V:
                return ImGuiKey_V;
            case platform::Key::X:
                return ImGuiKey_X;
            case platform::Key::Y:
                return ImGuiKey_Y;
            case platform::Key::Z:
                return ImGuiKey_Z;
            default:
                return ImGuiKey_None;
            }
        }
    }

    void FeedImGuiInput(ImGuiIO& io, const platform::WindowEvent& event)
    {
        if (const auto* moved = std::get_if<platform::PointerMoved>(&event))
        {
            io.AddMousePosEvent(static_cast<float>(moved->x), static_cast<float>(moved->y));
        }
        else if (const auto* wheel = std::get_if<platform::PointerScrolled>(&event))
        {
            io.AddMousePosEvent(static_cast<float>(wheel->x), static_cast<float>(wheel->y));
            devtools::AddImGuiMouseWheelEvent(io, wheel->deltaX, wheel->deltaY);
        }
        else if (const auto* button = std::get_if<platform::PointerButtonChanged>(&event))
        {
            io.AddMousePosEvent(static_cast<float>(button->x), static_cast<float>(button->y));
            io.AddMouseButtonEvent(button->button == platform::PointerButton::Left    ? 0
                                   : button->button == platform::PointerButton::Right ? 1
                                                                                      : 2,
                                   button->pressed);
        }
        else if (const auto* focus = std::get_if<platform::FocusChanged>(&event))
        {
            io.AddFocusEvent(focus->focused);
        }
        else if (std::holds_alternative<platform::PointerLeft>(event))
        {
            io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        }
        else if (std::holds_alternative<platform::PointerCaptureLost>(event))
        {
            for (int index = 0; index < 3; ++index)
            {
                io.AddMouseButtonEvent(index, false);
            }
        }
        else if (const auto* key = std::get_if<platform::KeyChanged>(&event))
        {
            switch (key->key)
            {
            case platform::Key::Shift:
                io.AddKeyEvent(ImGuiMod_Shift, key->pressed);
                break;
            case platform::Key::Control:
                io.AddKeyEvent(ImGuiMod_Ctrl, key->pressed);
                break;
            case platform::Key::Alt:
                io.AddKeyEvent(ImGuiMod_Alt, key->pressed);
                break;
            default:
                if (const auto translated = TranslateKey(key->key); translated != ImGuiKey_None)
                {
                    io.AddKeyEvent(translated, key->pressed);
                }
            }
        }
        else if (const auto* text = std::get_if<platform::TextInput>(&event))
        {
            io.AddInputCharacterUTF16(text->codeUnit);
        }
    }
}
