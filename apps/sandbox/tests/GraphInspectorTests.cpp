#include "GraphInspector.h"

#include <imgui.h>

#include <iostream>
#include <memory>
#include <stdexcept>

namespace
{
    using origo::sandbox::GraphInspection;
    namespace rg = origo::rendergraph;

    std::string ReadPanel(const std::optional<GraphInspection>& submission)
    {
        std::string text;
        auto& platform = ImGui::GetPlatformIO();
        platform.Platform_ClipboardUserData = &text;
        platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* value)
        { *static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData) = value; };
        ImGui::NewFrame();
        ImGui::SetNextWindowSize({424, 248});
        ImGui::Begin("Inspector test");
        ImGui::LogToClipboard();
        origo::sandbox::DrawGraphInspector(submission);
        ImGui::LogFinish();
        ImGui::End();
        ImGui::Render();
        platform.Platform_ClipboardUserData = nullptr;
        if (ImGui::GetDrawData()->TotalVtxCount == 0)
        {
            throw std::runtime_error("inspector did not generate draw data");
        }
        return text;
    }
}

int main()
try
{
    const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(
        ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {544, 336};
    io.Fonts->Build();
    if (ReadPanel(std::nullopt).find("No submitted output yet.") == std::string::npos)
    {
        throw std::runtime_error("missing empty submission state");
    }

    rg::GraphSnapshot graph;
    graph.passes.push_back({.name = "Read fixture color", .kind = rg::PassKind::Graphics});
    graph.resources.push_back({.name = "Fixture color"});
    graph.synchronization.hazards.push_back({.kind = rg::HazardKind::ReadAfterWrite});
    graph.synchronization.barriers.push_back({.resource = 0, .beforePass = 0, .hazards = {0}});
    const auto text = ReadPanel(GraphInspection{"Fixture case", 11, 17, graph});
    for (const auto label : {"Fixture case", "Color V1: 11", "Output V2: 17", "Read fixture color",
                             "Fixture color - read after write"})
    {
        if (text.find(label) == std::string::npos)
        {
            throw std::runtime_error(std::string("missing inspector text: ") + label);
        }
    }
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
