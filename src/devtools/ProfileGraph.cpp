#include "ProfilerDetails.h"

#include <origo/devtools/GraphInspector.h>

#include <imgui.h>

#include <algorithm>

namespace origo::devtools::detail
{
    namespace
    {
        const char* RoleName(GraphRole role)
        {
            return role == GraphRole::Scene    ? "Scene"
                   : role == GraphRole::Output ? "Output"
                                               : "Independent";
        }

        const char* RetentionName(GraphRetention status)
        {
            using enum GraphRetention;
            switch (status)
            {
            case NoSubmission:
                return "No submission";
            case NotRequested:
                return "Graph not requested";
            case Retained:
                return "Retained";
            case Evicted:
                return "Graph evicted";
            case Busy:
                return "Graph budget full";
            case TooLarge:
                return "Graph exceeds byte budget";
            case Failed:
                return "Graph recording failed";
            case Invalid:
                return "Invalid graph identity";
            }
            return "Unknown";
        }
    }

    bool MatchedColor(const profiling::Sample& s)
    {
        return s.sceneGraph.id.point && s.outputGraph.id.point && s.color &&
               s.sceneGraph.id.device == s.outputGraph.id.device &&
               s.sceneGraph.id.queue == s.outputGraph.id.queue &&
               s.producerPoint == s.sceneGraph.id.point && s.producerColor == s.color;
    }

    void ProfilerDetails::Locate(ProfileGraphKey key, std::optional<size_t> pass)
    {
        m_Navigate = key;
        auto& selected = m_Selected[key.role == GraphRole::Output];
        selected = pass ? std::optional{Selection{key, *pass}} : std::nullopt;
        m_RevealTime = m_RevealGraph = true;
    }

    std::optional<size_t> ProfilerDetails::Selected(ProfileGraphKey key) const
    {
        const auto& selected = m_Selected[key.role == GraphRole::Output];
        return selected && selected->graph == key ? std::optional{selected->pass} : std::nullopt;
    }

    void ProfilerDetails::DrawGraph(const ProfileView& view, bool output, ProfilerHistory& history,
                                    ProfilerAction& action, const GraphRequest& request,
                                    bool recording)
    {
        using Kind = ProfilerAction::Kind;
        using Stage = GraphRequest::Stage;
        const auto& sample = *view.sample;
        const auto& graph = output ? view.output : view.scene;
        const auto& gpu = output ? sample.outputGraph : sample.sceneGraph;
        const auto& key = graph.key;
        const auto selected = Selected(key);
        const auto target = selected ? IdentifyPass(view, key.role, *selected) : std::nullopt;
        const auto hold = [&]
        {
            if (view.mode == ProfileMode::Live)
            {
                action = {Kind::Hold, view.handle};
            }
        };
        ImGui::TextColored({0.52f, 0.86f, 1.0f, 1.0f}, "%s graph %llu   submit %llu @ %llu",
                           RoleName(key.role), gpu.id.graph, gpu.id.submission, gpu.id.point);
        if ((sample.scene || sample.color) && sample.outputGraph.id.point)
        {
            if (MatchedColor(sample))
            {
                ImGui::SameLine();
                if (ImGui::SmallButton(output ? (sample.scene ? "Scene source" : "Graph source")
                                              : "Color output"))
                {
                    hold();
                    const auto other = output ? view.scene.key : view.output.key;
                    Locate(other, Selected(other));
                }
                ImGui::SetItemTooltip("Color %llu from point %llu", sample.color,
                                      sample.producerPoint);
            }
            else
            {
                ImGui::TextDisabled("Color source not verified");
            }
        }
        else if (sample.scene)
        {
            ImGui::SameLine();
            ImGui::TextDisabled("No output");
        }
        if (request.stage == Stage::Pending || request.stage == Stage::Recording)
        {
            ImGui::Text("Waiting for %s graph", RoleName(request.role));
            ImGui::SameLine();
            if (request.stage == Stage::Pending && ImGui::SmallButton("Cancel request"))
            {
                action.kind = Kind::CancelGraph;
            }
        }
        else
        {
            ImGui::BeginDisabled(!recording);
            if (ImGui::SmallButton("Record next graph"))
            {
                action.kind = Kind::RecordGraph;
                action.role = key.role;
                action.handle = view.handle;
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("Keep the next %s graph only. Recording must be on.",
                                  RoleName(key.role));
            }
        }
        if (target)
        {
            ImGui::SameLine();
            const bool tracking = history.Target() == target;
            if (ImGui::SmallButton(tracking ? "Untrack pass" : "Track pass"))
            {
                history.TrackPass(tracking ? std::nullopt : target);
            }
            ImGui::SameLine();
            const bool waiting =
                request.stage == Stage::Pending || request.stage == Stage::Recording;
            ImGui::BeginDisabled(waiting || target->name.empty() ||
                                 target->name.size() >= gpu.target.size());
            if (ImGui::SmallButton("Time selected"))
            {
                action.kind = Kind::TimePass;
                action.role = key.role;
                action.passName = target->name;
                action.occurrence = target->occurrence;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("%s", waiting ? "Finish or cancel the graph request first."
                                                : "Switch GPU recording to Selected for this "
                                                  "occurrence only on the next operation.");
            }
            ImGui::EndDisabled();
        }
        if (request.stage == Stage::Finished)
        {
            if (request.result == GraphRetention::Retained)
            {
                if (ImGui::SmallButton("Jump"))
                {
                    action = {Kind::Hold, request.handle};
                    action.revealHistory = true;
                    Locate(request.key);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Release"))
                {
                    action.kind = Kind::CancelGraph;
                }
                ImGui::SameLine();
            }
            if (request.handle.key.operation)
            {
                ImGui::Text("%s #%llu graph %llu: %s", RoleName(request.role),
                            request.handle.key.operation, request.key.submission.graph,
                            RetentionName(request.result));
            }
            else
            {
                ImGui::Text("%s: %s", RoleName(request.role), RetentionName(request.result));
            }
        }
        else if (request.stage == Stage::Cancelled)
        {
            ImGui::TextDisabled("Graph request closed");
        }
        if (const auto& tracked = history.Target())
        {
            const auto match = ResolvePass(view, *tracked);
            ImGui::Text("Tracking %s %s [%zu]: %s", RoleName(tracked->role), tracked->name.c_str(),
                        tracked->occurrence, DescribeMatch(match.state));
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear track"))
            {
                history.TrackPass({});
            }
        }
        if (!graph.plan || !graph.recorded)
        {
            ImGui::TextDisabled("%s", RetentionName(graph.state));
            if (graph.state == GraphRetention::Busy || graph.state == GraphRetention::TooLarge)
            {
                ImGui::Text("Need %zu bytes; available %zu bytes, %zu slots", graph.requiredBytes,
                            graph.available.bytes, graph.available.graphs);
            }
            if (gpu.barriers)
            {
                const auto& b = *gpu.barriers;
                ImGui::Text("Barriers: base %llu   resolved %llu   recorded %llu", b.base,
                            b.resolved, b.recorded);
                ImGui::TextDisabled("Totals only. No per-barrier or capture details.");
            }
            return;
        }
        ImGui::Separator();
        // Keep the inner pane scrollable even when history leaves only a few lines.
        const auto height =
            std::max(ImGui::GetContentRegionAvail().y, 7 * ImGui::GetTextLineHeightWithSpacing());
        if (ImGui::BeginChild("Inspector", {0, height}, 0, ImGuiWindowFlags_HorizontalScrollbar))
        {
            const auto clicked =
                DrawGraphInspector(GraphInspection{"Graph",
                                                   RoleName(key.role),
                                                   {},
                                                   *graph.plan,
                                                   graph.recorded,
                                                   graph.baseBarriers,
                                                   gpu.state == profiling::Availability::Available},
                                   selected, m_RevealGraph);
            m_RevealGraph = false;
            if (clicked)
            {
                hold();
                action.revealHistory = true;
                Locate(key, clicked);
                m_NarrowGraph = false;
            }
        }
        ImGui::EndChild();
    }
}
