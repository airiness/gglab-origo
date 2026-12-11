#include <origo/core/Require.h>
#include <origo/devtools/ImGuiInput.h>
#include <origo/platform/Win32Window.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <array>
#include <iostream>

int main()
try
{
    using namespace origo;
    auto opened =
        platform::Win32Window::Create({L"OrigoWindowInputTest", L"Wheel input", {64, 64}});
    core::Require(std::holds_alternative<std::unique_ptr<platform::Win32Window>>(opened),
                  "could not create the hidden input test window");
    auto& window = *std::get<std::unique_ptr<platform::Win32Window>>(opened);
    const auto handle = static_cast<HWND>(window.GetNativeHandle().hwnd);
    struct WheelInput
    {
        UINT message;
        int16_t delta;
        platform::PointerScrolled expected;
    };
    constexpr std::array inputs{
        WheelInput{WM_MOUSEWHEEL, 60, {0, 0.5f, 15, 30}},
        WheelInput{WM_MOUSEHWHEEL, 120, {1, 0, 35, 20}},
        WheelInput{WM_MOUSEWHEEL, -120, {0, -1, -4, 15}},
        WheelInput{WM_MOUSEHWHEEL, -60, {-0.5f, 0, 20, -10}},
    };
    for (const auto& input : inputs)
    {
        POINT position{input.expected.x, input.expected.y};
        core::Require(ClientToScreen(handle, &position) != 0, "could not place the wheel event");
        core::Require(PostMessageW(handle, input.message, MAKEWPARAM(0, input.delta),
                                   MAKELPARAM(position.x, position.y)) != 0,
                      "could not post a wheel message");
    }
    auto result = window.PumpEvents();
    core::Require(std::holds_alternative<std::span<const platform::WindowEvent>>(result),
                  "could not pump wheel messages");

    const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(
        ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {64, 64};
    core::Require(io.Fonts->Build(), "could not build the test font atlas");
    size_t index = 0;
    for (const auto& event : std::get<std::span<const platform::WindowEvent>>(result))
    {
        if (const auto* wheel = std::get_if<platform::PointerScrolled>(&event))
        {
            core::Require(index < inputs.size(), "duplicate wheel event");
            const auto expected = inputs[index++].expected;
            core::Require(wheel->deltaX == expected.deltaX && wheel->deltaY == expected.deltaY &&
                              wheel->x == expected.x && wheel->y == expected.y,
                          "wheel event lost its axis, sign, precision, order or client position");
            devtools::AddImGuiMouseWheelEvent(io, wheel->deltaX, wheel->deltaY);
            ImGui::NewFrame();
            core::Require(io.MouseWheelH == -expected.deltaX && io.MouseWheel == expected.deltaY,
                          "wheel event did not reach ImGui with its axis and direction");
            ImGui::EndFrame();
        }
    }
    core::Require(index == inputs.size(), "missing wheel events");
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
