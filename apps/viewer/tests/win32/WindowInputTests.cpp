#include <origo/app/ImGuiSession.h>
#include <origo/app/Window.h>
#include <origo/core/Require.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <array>
#include <iostream>
#include <memory>
#include <string>

#include <imgui.h>

int main()
try
{
    using namespace origo;
    const auto id = L"OrigoWindowInputTest" + std::to_wstring(GetCurrentProcessId());
    app::Window window(
        {.id = id.c_str(), .title = L"Input", .clientExtent = {64, 64}, .preciseEventWait = true});
    // Only the test needs a native handle for injecting messages.
    const auto handle = FindWindowW(id.c_str(), nullptr);
    core::Require(handle && GetWindowThreadProcessId(handle, nullptr) == GetCurrentThreadId(),
                  "could not find the test window");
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
    const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(
        ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {64, 64};
    core::Require(io.Fonts->Build(), "could not build the test font atlas");
    size_t index = 0;
    for (const auto& event : window.PumpEvents())
    {
        if (const auto* wheel = std::get_if<platform::PointerScrolled>(&event))
        {
            core::Require(index < inputs.size(), "duplicate wheel event");
            const auto expected = inputs[index++].expected;
            core::Require(wheel->deltaX == expected.deltaX && wheel->deltaY == expected.deltaY &&
                              wheel->x == expected.x && wheel->y == expected.y,
                          "wheel event lost its axis, sign, precision, order or client position");
            app::FeedImGuiInput(io, event);
            ImGui::NewFrame();
            core::Require(io.MousePos.x == static_cast<float>(expected.x) &&
                              io.MousePos.y == static_cast<float>(expected.y),
                          "wheel coordinates did not reach ImGui");
            // With input trickling, ImGui defers a wheel event after a position change.
            if (io.MouseWheelH == 0 && io.MouseWheel == 0)
            {
                ImGui::EndFrame();
                ImGui::NewFrame();
            }
            core::Require(io.MouseWheelH == -expected.deltaX && io.MouseWheel == expected.deltaY,
                          "wheel event did not reach ImGui with its axis and direction");
            ImGui::EndFrame();
        }
    }
    core::Require(index == inputs.size(), "missing wheel events");

    app::FeedImGuiInput(io, platform::KeyChanged{platform::Key::Enter, true});
    ImGui::NewFrame();
    core::Require(ImGui::IsKeyPressed(ImGuiKey_Enter), "missing Enter press");
    ImGui::EndFrame();
    app::FeedImGuiInput(io, platform::FocusChanged{false});
    ImGui::NewFrame();
    core::Require(!ImGui::IsKeyDown(ImGuiKey_Enter), "lost focus left Enter held");
    ImGui::EndFrame();
    app::FeedImGuiInput(io, platform::FocusChanged{true});
    app::FeedImGuiInput(io, platform::TextInput{u'9'});
    ImGui::NewFrame();
    core::Require(io.InputQueueCharacters.Size == 1 && io.InputQueueCharacters[0] == '9',
                  "text input did not resume after focus change");
    ImGui::EndFrame();

    core::Require(PostMessageW(handle, WM_KEYDOWN, VK_ESCAPE, 1) &&
                      PostMessageW(handle, WM_KEYDOWN, VK_ESCAPE, 0x40000001) &&
                      PostMessageW(handle, WM_KEYUP, VK_ESCAPE, 1) &&
                      PostMessageW(handle, WM_CLOSE, 0, 0),
                  "could not post key and close messages");
    // A queued close must interrupt even a long frame wait. The test timeout is 15 s.
    window.WaitForEvents(60'000);
    size_t keyCount = 0;
    bool closed = false;
    for (const auto& event : window.PumpEvents())
    {
        if (const auto* key = std::get_if<platform::KeyChanged>(&event))
        {
            core::Require(key->key == platform::Key::Escape && key->pressed == (keyCount == 0),
                          "incorrect Escape transition");
            ++keyCount;
        }
        closed |= std::holds_alternative<platform::WindowCloseRequested>(event);
    }
    core::Require(keyCount == 2 && closed && !window.HasThreadQuit() && IsWindow(handle),
                  "closing a window must leave teardown to its owner");

    // A consumer can stop reading at WM_CLOSE even when the pump also consumed WM_QUIT.
    core::Require(PostMessageW(handle, WM_CLOSE, 0, 0) != 0, "could not post a close request");
    PostQuitMessage(0);
    bool sawClose = false;
    bool sawQuit = false;
    for (const auto& event : window.PumpEvents())
    {
        sawClose |= std::holds_alternative<platform::WindowCloseRequested>(event);
        if (std::holds_alternative<platform::WindowThreadQuit>(event))
        {
            sawQuit = sawClose;
        }
    }
    core::Require(sawQuit && window.HasThreadQuit(), "lost thread quit after window close");
    static_cast<void>(window.PumpEvents());
    core::Require(window.HasThreadQuit(), "a later pump forgot the thread quit");
    core::Require(!app::Window::ConsumeThreadQuit(), "a consumed quit was still pending");
    PostQuitMessage(0);
    core::Require(app::Window::ConsumeThreadQuit() && !app::Window::ConsumeThreadQuit(),
                  "a quit during teardown must be consumed once");
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
