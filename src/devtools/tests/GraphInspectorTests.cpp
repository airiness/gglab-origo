#include <origo/devtools/GraphInspector.h>

#include <imgui.h>
#include <origo/rendergraph/Execution.h>

#include <array>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace
{
    namespace tools = origo::devtools;
    using tools::GraphInspection;
    namespace rg = origo::rendergraph;

    using Pass = std::optional<rg::PassIndex>;
    std::string ReadPanel(const std::optional<GraphInspection>& submission, Pass focus = {},
                          Pass* clicked = nullptr, const char* window = "Inspector test")
    {
        std::string text;
        auto& platform = ImGui::GetPlatformIO();
        platform.Platform_ClipboardUserData = &text;
        platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* value)
        { *static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData) = value; };
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize({524, 320});
        ImGui::Begin(window, nullptr, ImGuiWindowFlags_NoTitleBar);
        ImGui::LogToClipboard();
        const auto result = tools::DrawGraphInspector(submission, focus, focus.has_value());
        if (clicked)
        {
            *clicked = result;
        }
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

    void CheckRecordedCommands()
    {
        rg::GraphSnapshot graph;
        graph.passes.push_back({.name = "Generate", .kind = rg::PassKind::Compute});
        graph.passes.push_back({.name = "Render", .kind = rg::PassKind::Graphics});
        rg::GraphRunRecord run;
        run.passes = {0, 1};
        run.commands.push_back({0, "Build", std::array<uint32_t, 3>{2, 3, 4}, {0, 1}});
        run.commands.push_back({1, "Background", origo::rhi::DrawArguments{1, 3, 2, 4}, {0}});
        // Keep the parameter token distinct from its position in the command's access list.
        run.commands.push_back(
            {1,
             "Consume",
             rg::RecordedMeshDraw{3, {20, sizeof(origo::rhi::MeshIndirectRecord)}},
             {0, 3, 1, 2}});
        const GraphInspection item{"Case", "Mixed", {}, graph, &run};
        const auto check = [&](Pass focus, const char* window, bool inputs)
        {
            const auto panel = ReadPanel(item, focus, nullptr, window);
            const auto has = [&](const char* text)
            { return panel.find(text) != std::string::npos; };
            if ((!focus && !has("Dispatch Build   2 x 3 x 4")) ||
                !has("Draw Background   vertices 1+3   instances 2+4") ||
                !has("DrawMeshIndirect Consume   arguments #3   bytes 20+12") ||
                !has("Accesses: #0 #3 #1 #2") ||
                has("Command 2   program 42   variant 7") != inputs ||
                has("List = access #2   bytes 0+192") != inputs)
            {
                throw std::runtime_error("wrong recorded command display: " + panel);
            }
        };
        check({}, "Default commands", false);
        check(1, "Selected commands", false);
        run.inputStatus = rg::ShaderInputStatus::Available;
        run.shaderInputs.push_back(
            {2,
             42,
             7,
             {{"List",
               rg::RecordedView{2, origo::rhi::DescriptorKind::RawBufferSrv, {0, 192}, 0}}}});
        check({}, "Default inputs", true);
        check(1, "Selected inputs", true);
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
    graph.resources.push_back({.name = "Capture color"});
    rg::GraphRunRecord run;
    run.barriers.push_back({{.resource = 1, .beforePass = 0, .hazards = {0}}});
    const std::array labels{tools::GraphSubmissionLabel{"Scene Submission", 11},
                            tools::GraphSubmissionLabel{"Output Submission", 17}};
    const auto planned = ReadPanel(GraphInspection{"Case", "Fixture case", labels, graph});
    const auto text = ReadPanel(GraphInspection{"Case", "Fixture case", labels, graph, &run});
    if (planned.find("Fixture color - read after write") == std::string::npos ||
        text.find("Fixture color - read after write") != std::string::npos)
    {
        throw std::runtime_error("the inspector must prefer barriers from the recording");
    }
    for (const auto label : {"Case: Fixture case", "Scene Submission: 11", "Output Submission: 17",
                             "Read fixture color", "Capture color - read after write"})
    {
        if (text.find(label) == std::string::npos)
        {
            throw std::runtime_error(std::string("missing inspector text: ") + label);
        }
    }
    graph.passes.push_back(graph.passes.front());
    run.passes = {0, 1};
    run.commands.push_back({1, "Consume work", std::array<uint32_t, 3>{2, 3, 4}, {0, 1}});
    const auto base = graph.synchronization.barriers;
    graph.synchronization.barriers.front().destination = {origo::rhi::PipelineStage::Copy,
                                                          origo::rhi::Access::CopyWrite};
    const GraphInspection item{"Case", "Repeated", {}, graph, &run, &base};
    const auto focused = ReadPanel(item, 1);
    if (focused.find("Dispatch Consume work   2 x 3 x 4") == std::string::npos ||
        focused.find("Accesses: #0 #1") == std::string::npos)
    {
        throw std::runtime_error("external selection did not reveal recorded commands");
    }
    const auto click = [&](float x, float y)
    {
        io.AddMousePosEvent(x, y);
        ReadPanel(item);
        io.AddMouseButtonEvent(0, true);
        Pass clicked;
        ReadPanel(item, {}, &clicked);
        io.AddMouseButtonEvent(0, false);
        ReadPanel(item);
        return clicked;
    };
    // Inspecting an unsubmitted graph has no side effects outside this ImGui context.
    if (click(78, 73) != 0)
    {
        throw std::runtime_error("click did not return the first local node");
    }
    click(185, 35);
    const auto comparison = ReadPanel(item);
    for (const auto* expected :
         {"base 1   resolved 1   recorded 1", "Base / resolved: changed",
          "Resolved / recorded: missing Fixture color", "Resolved / recorded: added Capture color"})
    {
        if (comparison.find(expected) == std::string::npos)
        {
            throw std::runtime_error(std::string("missing ") + expected + ": " + comparison);
        }
    }
    run.captures.push_back({0, {.pass = 0, .position = rg::PassBoundary::After}});
    run.barriers.push_back({base.front(), 0, true});
    graph.synchronization.observations.push_back({{}, base});
    const auto capture = ReadPanel(item);
    if (capture.find("resolved 1   recorded 3") == std::string::npos ||
        capture.find("After copy: match") == std::string::npos ||
        capture.find("1 capture transitions and 1 readback barriers") == std::string::npos)
    {
        throw std::runtime_error("capture transitions or host visibility lost: " + capture);
    }
    CheckRecordedCommands();
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
