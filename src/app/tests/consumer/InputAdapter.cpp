#include <origo/app/ImGuiInput.h>

#include <imgui.h>

#include <iostream>
#include <memory>

int main()
{
    using namespace origo;
    const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(
        ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {64, 64};
    io.ConfigInputTrickleEventQueue = false;
    if (!io.Fonts->Build())
    {
        return 1;
    }

    app::FeedImGuiInput(io, platform::KeyChanged{platform::Key::Control, true});
    app::FeedImGuiInput(io, platform::KeyChanged{platform::Key::Enter, true});
    app::FeedImGuiInput(io, platform::TextInput{u'x'});
    app::FeedImGuiInput(io,
                        platform::PointerButtonChanged{platform::PointerButton::Left, true, 4, 6});
    app::FeedImGuiInput(io, platform::PointerScrolled{0.5f, -1, 12, 18});
    ImGui::NewFrame();
    // ImGui measures the horizontal wheel to the left. Text and wheel deltas expose double feeds.
    const bool once = io.KeyCtrl && ImGui::IsKeyDown(ImGuiKey_Enter) && io.MouseDown[0] &&
                      io.MousePos.x == 12 && io.MousePos.y == 18 && io.MouseWheelH == -0.5f &&
                      io.MouseWheel == -1 && io.InputQueueCharacters.Size == 1 &&
                      io.InputQueueCharacters[0] == 'x';
    ImGui::EndFrame();

    app::FeedImGuiInput(io, platform::PointerCaptureLost{});
    ImGui::NewFrame();
    const bool released = !io.MouseDown[0] && ImGui::IsKeyDown(ImGuiKey_Enter) &&
                          io.MouseWheelH == 0 && io.MouseWheel == 0 &&
                          io.InputQueueCharacters.empty();
    ImGui::EndFrame();
    app::FeedImGuiInput(io, platform::FocusChanged{false});
    ImGui::NewFrame();
    const bool cleared = !io.KeyCtrl && !ImGui::IsKeyDown(ImGuiKey_Enter);
    ImGui::EndFrame();
    if (!once || !released || !cleared)
    {
        std::cerr << "Unexpected ImGui input transfer or release\n";
        return 1;
    }
    return 0;
}
