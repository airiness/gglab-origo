#pragma once

#include "ProgramDigest.h"
#include "WindowClear.h"

#include <ImGuiProgram.h>
#include <origo/app/ImGuiSession.h>
#include <origo/platform/ExecutableDirectory.h>

#include <iostream>
#include <imgui.h>

namespace consumer
{
    // Only the renderer, the atlas and one draw stream use the descriptor heap.
    inline constexpr origo::rhi::BindlessDesc kUiBindings{.resourceCapacity = 128,
                                                          .samplerCapacity = 4};

    inline auto StartOverlay(origo::rhi::Device& device)
    {
        namespace app = origo::app;
        const auto directory = origo::platform::GetExecutableDirectory();
        if (const auto* error = std::get_if<std::error_code>(&directory))
        {
            throw std::system_error(*error, "Cannot locate window executable");
        }
        const auto path = std::get<std::filesystem::path>(directory) / app::kImGuiProgram;
        auto bytes = app::ReadImGuiShader(path, "window");
        std::cout << "Window UI requires " << path.string() << " profiles=" << app::kImGuiProfiles
                  << std::endl;
        // Session construction checks both shader stages against the actual device.
        auto session = std::make_unique<app::ImGuiSession>(device, bytes);
        origo::core::Require(Digest(bytes) == app::kImGuiSha256,
                             "Window UI: stale or substituted ImGui container");
        session->UploadFont();
        std::cout << "Uploaded default font atlas" << std::endl;
        return session;
    }

    // Lives outside the submission try block so cancellation can still borrow the vertices.
    struct WindowOverlay
    {
        std::vector<origo::rendergraph::ImportBinding> imports;
        std::vector<origo::rendergraph::PassCallback> callbacks;
        std::optional<origo::devtools::ImGuiDrawPass> draw;

        origo::rendergraph::ExecutionPlan Prepare(origo::app::ImGuiSession& session,
                                                  const origo::rhi::SwapchainInfo& info,
                                                  std::array<float, 4> color, bool& selected)
        {
            namespace rg = origo::rendergraph;
            session.BeginFrame(info.extent);
            if (ImGui::IsKeyPressed(ImGuiKey_Enter, false))
            {
                selected = !selected;
            }
            auto& panel = *ImGui::GetForegroundDrawList();
            panel.AddRectFilled({24, 24}, {144, 72}, IM_COL32_BLACK);
            panel.AddRectFilled({32, 32}, {56, 64},
                                selected ? IM_COL32(255, 255, 0, 255) : IM_COL32(0, 255, 0, 255));
            panel.AddText({64, 40}, IM_COL32_WHITE, "External UI");
            ImGui::Render();

            rg::Graph graph;
            const auto background = WindowBackground(graph, info, color).first;
            draw = session.GetRenderer().AddDrawPass({graph, imports, callbacks}, background,
                                                     info.format, info.extent,
                                                     *ImGui::GetDrawData(), "Window overlay");
            origo::core::Require(draw.has_value(), "Empty window overlay");
            graph.Export(draw->output.version, {rg::Usage::Present}, rg::TextureRange{});
            return std::get<rg::ExecutionPlan>(graph.Compile({.attachmentLoadStore = true}));
        }
    };
}
