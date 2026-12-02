#include "GraphInspector.h"

#include <imgui.h>

namespace origo::sandbox
{
    namespace
    {
        namespace rg = rendergraph;

        constexpr const char* HazardName(rg::HazardKind kind)
        {
            switch (kind)
            {
            case rg::HazardKind::ReadAfterWrite:
                return "read after write";
            case rg::HazardKind::WriteAfterRead:
                return "write after read";
            case rg::HazardKind::WriteAfterWrite:
                return "write after write";
            case rg::HazardKind::LayoutTransition:
                return "layout transition";
            case rg::HazardKind::Visibility:
                return "visibility";
            }
            return "unknown";
        }

        void ShowBarriers(const rg::GraphSnapshot& snapshot, std::optional<rg::PassIndex> pass)
        {
            for (const auto& barrier : snapshot.synchronization.barriers)
            {
                if (barrier.beforePass != pass)
                {
                    continue;
                }
                std::string reasons;
                for (const auto index : barrier.hazards)
                {
                    if (!reasons.empty())
                    {
                        reasons += ", ";
                    }
                    reasons += HazardName(snapshot.synchronization.hazards[index].kind);
                }
                ImGui::BulletText("%s - %s", snapshot.resources[barrier.resource].name.c_str(),
                                  reasons.c_str());
            }
        }
    }

    void DrawGraphInspector(const std::optional<GraphInspection>& submission)
    {
        if (!submission)
        {
            ImGui::TextUnformatted("No submitted output yet.");
            return;
        }
        ImGui::Text("Case: %s", submission->caseName);
        ImGui::Text("Color V1: %llu    Output V2: %llu",
                    static_cast<unsigned long long>(submission->colorSubmission),
                    static_cast<unsigned long long>(submission->outputSubmission));
        const auto& graph = submission->graph;
        for (rendergraph::PassIndex pass = 0; pass < graph.passes.size(); ++pass)
        {
            ImGui::PushID(static_cast<int>(pass));
            if (ImGui::TreeNodeEx(graph.passes[pass].name.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
            {
                ShowBarriers(graph, pass);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (ImGui::TreeNodeEx("Final target state", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ShowBarriers(graph, std::nullopt);
            ImGui::TreePop();
        }
    }
}
