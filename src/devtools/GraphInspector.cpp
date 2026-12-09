#include <origo/devtools/GraphInspector.h>

#include <imgui.h>
#include <origo/rendergraph/Execution.h>

#include <string>

namespace origo::devtools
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

        void ShowBarrier(const rg::GraphSnapshot& snapshot, const rg::PlannedBarrier& barrier,
                         std::optional<rg::PassIndex> pass)
        {
            if (barrier.beforePass != pass)
            {
                return;
            }
            std::string reasons;
            for (const auto index : barrier.hazards)
            {
                if (index >= snapshot.synchronization.hazards.size())
                {
                    continue;
                }
                if (!reasons.empty())
                {
                    reasons += ", ";
                }
                reasons += HazardName(snapshot.synchronization.hazards[index].kind);
            }
            const auto* resource = barrier.resource < snapshot.resources.size()
                                       ? snapshot.resources[barrier.resource].name.c_str()
                                       : "Capture resource";
            ImGui::BulletText("%s - %s", resource, reasons.empty() ? "barrier" : reasons.c_str());
        }

        void ShowBarriers(const GraphInspection& inspection, std::optional<rg::PassIndex> pass)
        {
            if (inspection.run)
            {
                for (const auto& recorded : inspection.run->barriers)
                {
                    ShowBarrier(inspection.graph, recorded.barrier, pass);
                }
            }
            else
            {
                for (const auto& barrier : inspection.graph.synchronization.barriers)
                {
                    ShowBarrier(inspection.graph, barrier, pass);
                }
            }
        }

        void ShowAccesses(const rg::GraphSnapshot& graph, const rg::PlannedPass& pass)
        {
            if (!pass.accesses.empty() && ImGui::TreeNode("Accesses"))
            {
                for (const auto& access : pass.accesses)
                {
                    const auto mode = access.mode == rg::AccessMode::Read    ? "read"
                                      : access.mode == rg::AccessMode::Write ? "write"
                                                                             : "read/write";
                    ImGui::BulletText("%s - %s",
                                      graph.resources[access.input.resource].name.c_str(), mode);
                }
                ImGui::TreePop();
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
        ImGui::Text("%s: %s", submission->nameLabel, submission->name);
        for (const auto& field : submission->submissions)
        {
            if (&field != submission->submissions.data())
            {
                ImGui::SameLine(0, 16);
            }
            ImGui::Text("%s: %llu", field.label, static_cast<unsigned long long>(field.value));
        }
        const auto& graph = submission->graph;
        for (rendergraph::PassIndex pass = 0; pass < graph.passes.size(); ++pass)
        {
            ImGui::PushID(static_cast<int>(pass));
            if (ImGui::TreeNodeEx(graph.passes[pass].name.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
            {
                ShowBarriers(*submission, pass);
                ShowAccesses(graph, graph.passes[pass]);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (ImGui::TreeNodeEx("Final target state", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ShowBarriers(*submission, std::nullopt);
            ImGui::TreePop();
        }
    }
}
