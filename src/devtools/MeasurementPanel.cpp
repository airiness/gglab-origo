#include <origo/devtools/MeasurementPanel.h>

#include "ProfilerDetails.h"

#include <algorithm>
#include <format>
#include <imgui.h>

namespace origo::devtools
{
    namespace p = profiling;
    using Timing = p::TimingDetail;

    const char* MeasurementLimits::Refusal(const MeasurementSettings& s) const
    {
        if ((independent && s.anchor == p::Anchor::Scene) ||
            (!independent && s.anchor == p::Anchor::Independent))
        {
            return "This host does not submit that graph role.";
        }
        if (s.members <= 0 || s.warmup < 0 || s.attempts < s.members ||
            s.warmup > s.attempts - s.members || s.deadlineMs <= 0)
        {
            return "Use a positive count and deadline. Attempts must cover warm-up plus members.";
        }
        const auto count = static_cast<size_t>(s.members);
        if (count > maxMembers || count > history.PinsAvailable() || !history.CanFreeze(count))
        {
            return "Not enough retention capacity. Reduce members or release held records.";
        }
        if (s.timing != Timing::Off && !gpu)
        {
            return "GPU timestamps unavailable. Choose CPU and clear the GPU requirements.";
        }
        if (s.timing == Timing::Off && (s.requireScene || s.requireOutput))
        {
            return "Required GPU time needs GPU timing enabled.";
        }
        if (s.timing == Timing::Selected &&
            ((!selectedScene && !selectedOutput) || (s.requireScene && !selectedScene) ||
             (s.requireOutput && !selectedOutput)))
        {
            return independent ? "Choose a pass to time in the profiler first."
                               : "Choose the required pass targets in Recording first.";
        }
        if (s.requireWork && (!work || !workBytes))
        {
            return "Required work needs active geometry observation and a readback budget.";
        }
        return nullptr;
    }

    namespace
    {
        using Kind = MeasurementCommand::Kind;
        using detail::Name;

        void DescribeItem(PanelLayout* layout, const char* name)
        {
            if (layout && ImGui::IsItemVisible())
            {
                const auto low = ImGui::GetItemRectMin();
                const auto high = ImGui::GetItemRectMax();
                layout->push_back({name, {low.x, low.y, high.x, high.y}});
            }
        }

        const char* AnchorName(p::Anchor anchor)
        {
            switch (anchor)
            {
            case p::Anchor::Scene:
                return "Scene submission";
            case p::Anchor::Output:
                return "Output submission";
            case p::Anchor::Operation:
                return "Operation attempt";
            case p::Anchor::Independent:
                return "Independent graph";
            }
            std::terminate();
        }

        const char* StopName(p::StopReason reason)
        {
            switch (reason)
            {
            case p::StopReason::Complete:
                return "Collected";
            case p::StopReason::Deadline:
                return "Deadline";
            case p::StopReason::Stopped:
                return "Stopped";
            case p::StopReason::ConfigurationChanged:
                return "Configuration changed";
            case p::StopReason::AttemptLimit:
                return "Attempt limit";
            }
            std::terminate();
        }

        void Configure(MeasurementSettings& draft, const MeasurementLimits& limits,
                       MeasurementCommand& command, PanelLayout* layout)
        {
            ImGui::TextUnformatted("Measure from the next complete operation");
            ImGui::SetNextItemWidth(185);
            if (ImGui::BeginCombo("Anchor", AnchorName(draft.anchor)))
            {
                for (const auto anchor :
                     {limits.independent ? p::Anchor::Independent : p::Anchor::Scene,
                      p::Anchor::Output, p::Anchor::Operation})
                {
                    if (ImGui::Selectable(AnchorName(anchor), anchor == draft.anchor))
                    {
                        draft.anchor = anchor;
                    }
                    DescribeItem(layout, AnchorName(anchor));
                }
                ImGui::EndCombo();
            }
            DescribeItem(layout, "Measure anchor");
            if (ImGui::BeginTable("Plan", ImGui::GetContentRegionAvail().x > 790 ? 4 : 2))
            {
                const auto field = [&](const char* name, int& value)
                {
                    ImGui::TableNextColumn();
                    ImGui::SetNextItemWidth(100);
                    ImGui::InputInt(name, &value);
                    DescribeItem(layout, name);
                };
                field("Warm-up", draft.warmup);
                field("Members", draft.members);
                field("Attempts", draft.attempts);
                field("Deadline ms", draft.deadlineMs);
                ImGui::EndTable();
            }
            ImGui::TextUnformatted("CPU scopes + counters");
            for (auto [label, timing] : {std::pair{"CPU only", Timing::Off},
                                         {"Graph", Timing::Graph},
                                         {"All passes", Timing::All},
                                         {"Selected", Timing::Selected}})
            {
                ImGui::SameLine();
                if (ImGui::RadioButton(label, draft.timing == timing))
                {
                    draft.timing = timing;
                }
                DescribeItem(layout, label);
            }
            ImGui::TextUnformatted("Required");
            ImGui::SameLine();
            const auto* primary = limits.independent ? "Independent time" : "Scene time";
            ImGui::Checkbox(primary, &draft.requireScene);
            DescribeItem(layout, primary);
            ImGui::SameLine();
            ImGui::Checkbox("Output time", &draft.requireOutput);
            DescribeItem(layout, "Output time");
            if (!limits.independent)
            {
                ImGui::SameLine();
                ImGui::Checkbox("Work", &draft.requireWork);
                DescribeItem(layout, "Require work");
            }
            const auto count = static_cast<size_t>(std::max(0, draft.members));
            ImGui::Text("Pins %zu / %zu available   Snapshot %zu / %zu B available   GPU %s", count,
                        std::min(limits.maxMembers, limits.history.PinsAvailable()),
                        limits.history.SnapshotBytes(count).value_or(SIZE_MAX),
                        limits.history.SnapshotBytesAvailable(),
                        limits.gpu ? "supported" : "unavailable");
            if (limits.independent)
            {
                ImGui::TextDisabled("The independent graph produces the background. The output "
                                    "graph composites it with the menu.");
            }
            else if (limits.work)
            {
                const auto capacity =
                    limits.workCapacity ? std::to_string(*limits.workCapacity) : "auto";
                ImGui::Text("Work %s   Capacity %s   Budget %llu B",
                            limits.detailed ? "Detailed" : "Statistics", capacity.c_str(),
                            limits.workBytes);
            }
            else
            {
                ImGui::TextDisabled("Work off. Enable observation in the scene controls or launch "
                                    "with --geometry-work auto.");
            }
            if (!limits.independent && !limits.detailed)
            {
                ImGui::TextDisabled(
                    "Detailed requires --geometry-work detailed:auto or detailed:<capacity>.");
            }
            const auto* reason = limits.Refusal(draft);
            ImGui::BeginDisabled(reason != nullptr);
            if (ImGui::Button("Start measurement"))
            {
                command.kind = Kind::Start;
                command.settings = draft;
            }
            DescribeItem(layout, "Start measurement");
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextWrapped("%s", reason ? reason
                                            : "Uses the current workload. Recording settings are "
                                              "restored after collection.");
        }

        void Progress(const MeasurementView& view, MeasurementCommand& command, PanelLayout* layout)
        {
            const auto& w = *view.window;
            const auto& plan = w.Plan();
            const bool warm = w.State() == p::WindowState::Warmup;
            const bool collecting = w.State() == p::WindowState::Collecting;
            const auto progress = w.Progress();
            ImGui::Text("%s   /   %s",
                        warm         ? "Warm-up"
                        : collecting ? "Collecting"
                                     : "Recording",
                        AnchorName(plan.anchor));
            const auto total = warm ? plan.warmup : plan.members;
            const auto count = warm         ? w.Warmed()
                               : collecting ? w.Size() - progress.pending
                                            : w.Size();
            ImGui::ProgressBar(static_cast<float>(count) / static_cast<float>(total), {-1, 0});
            ImGui::Text("Warm-up %zu/%zu   Members %zu/%zu   Attempts %zu/%zu   Skipped %zu",
                        w.Warmed(), plan.warmup, w.Size(), plan.members, w.Attempts(),
                        plan.maxAttempts, w.Failures());
            ImGui::Text("Pending %zu   Failed %zu", progress.pending, progress.failed);
            if (view.firstWarmup)
            {
                ImGui::SameLine();
                ImGui::Text("  First warm-up #%llu", view.firstWarmup);
            }
            if (view.firstMember)
            {
                ImGui::SameLine();
                ImGui::Text("  First member #%llu", view.firstMember);
            }
            if (ImGui::Button("Stop measurement"))
            {
                command.kind = Kind::Stop;
            }
            DescribeItem(layout, "Stop measurement");
        }

        void DrawMember(const p::Sample& row)
        {
            ImGui::Text("Operation #%llu   Config %llu   %s", row.key.operation, row.configuration,
                        row.Eligible() ? "Eligible" : "Excluded");
            if (row.scene)
            {
                ImGui::SameLine();
                ImGui::Text("Sequence %llu", row.sequence);
            }
            if (row.presentation == p::Presentation::Pending)
            {
                ImGui::TextDisabled("Presentation pending at cutoff");
            }
            if (!row.valid)
            {
                ImGui::TextDisabled("Invalid operation");
            }
            const auto gpu = [](const char* role, const p::GpuRecord& graph)
            {
                ImGui::Text("%s  %s  Graph %llu  Submit %llu  Point %llu", role, Name(graph.state),
                            graph.id.graph, graph.id.submission, graph.id.point);
                if (graph.state == p::Availability::Available)
                {
                    ImGui::Text("  %.9g ns    [%llu, %llu) ticks", graph.graph.nanoseconds,
                                graph.graph.begin, graph.graph.end);
                }
                detail::DrawTimingIssues(graph);
            };
            if (row.workload.front())
            {
                ImGui::Text("Case %.*s", static_cast<int>(row.workload.size()),
                            row.workload.data());
            }
            gpu(row.scene ? "Scene" : "Independent", row.sceneGraph);
            gpu("Output", row.outputGraph);
            if (row.scene || row.work.state != p::Availability::NotSelected)
            {
                ImGui::Text("Work  %s", Name(row.work.state));
                if (row.work.state == p::Availability::Available || row.work.evidence)
                {
                    ImGui::SameLine();
                    ImGui::Text("%u requested   %u effective   %u dropped", row.work.requested,
                                row.work.effective, row.work.dropped);
                }
                if (row.work.state == p::Availability::Available && !row.work.effective)
                {
                    ImGui::TextDisabled("Zero items excluded from ns / item");
                }
            }
            if (row.scopeCount)
            {
                ImGui::Text("CPU [%llu, %llu)   %llu ticks/s", row.scopes[0].begin,
                            row.scopes[0].end, row.ticksPerSecond);
            }
        }

        void DrawRanks(const p::MeasurementSummary& summary, p::OperationKey& selected,
                       PanelLayout* layout, bool independent)
        {
            if (!ImGui::BeginTable("Ranks", 5,
                                   ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
            {
                return;
            }
            ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthFixed, 102);
            ImGui::TableSetupColumn("N", ImGuiTableColumnFlags_WidthFixed, 38);
            ImGui::TableSetupColumn("P50");
            ImGui::TableSetupColumn("P95");
            ImGui::TableSetupColumn("Max");
            ImGui::TableHeadersRow();
            const auto metric = [&](const char* label, const p::Distribution& distribution)
            {
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(label);
                ImGui::TableNextColumn();
                ImGui::Text("%zu", distribution.count);
                const auto rank = [&](const char* field, const std::optional<p::RankedValue>& value)
                {
                    ImGui::TableNextColumn();
                    if (!value)
                    {
                        ImGui::TextDisabled("-");
                        return;
                    }
                    ImGui::PushID(label);
                    ImGui::PushID(field);
                    const auto text = std::format("{:.6g}", value->value);
                    if (ImGui::Selectable(text.c_str(), selected == value->key))
                    {
                        selected = value->key;
                    }
                    if (layout)
                    {
                        DescribeItem(layout, std::format("{} {}", label, field).c_str());
                    }
                    ImGui::SetItemTooltip("Operation #%llu   %.17g", value->key.operation,
                                          value->value);
                    ImGui::PopID();
                    ImGui::PopID();
                };
                rank("P50", distribution.p50);
                rank("P95", distribution.p95);
                rank("Max", distribution.maximum);
            };
            metric("CPU ns", summary.cpuNs);
            metric(independent ? "Graph ns" : "Scene ns", summary.sceneNs);
            metric("Output ns", summary.outputNs);
            if (!independent)
            {
                metric("Items", summary.effectiveItems);
                metric("ns / item", summary.sceneNsPerEffectiveItem);
            }
            ImGui::EndTable();
        }
    }

    MeasurementCommand MeasurementPanel::Draw(const MeasurementView& view, PanelLayout* layout)
    {
        if (layout)
        {
            layout->clear();
        }
        MeasurementCommand command;
        if (!view.message.empty())
        {
            ImGui::TextWrapped("%s", view.message.c_str());
        }
        if (!view.window)
        {
            Configure(m_Draft, view.limits, command, layout);
        }
        else if (!view.review)
        {
            Progress(view, command, layout);
        }
        else
        {
            const auto& summary = *view.review;
            const auto& c = summary.coverage;
            const auto& w = *view.window;
            ImGui::Text("Review   %s   %s   %zu/%zu members   Cutoff %llu   Business %s",
                        StopName(summary.stop), summary.Success() ? "PASS" : "INCOMPLETE",
                        c.members, w.Plan().members, summary.snapshot->cutoff.position,
                        c.businessValid ? "valid" : "invalid");
            if (view.firstMember)
            {
                ImGui::SameLine();
                ImGui::Text("  First member #%llu", view.firstMember);
            }
            if (!view.limits.independent)
            {
                ImGui::Text("Joint %zu   Zero items skipped %zu", c.joint, c.joint - c.nonzeroWork);
                ImGui::SameLine();
            }
            ImGui::TextWrapped("Excluded %zu   Missing required %zu   Pending at cutoff %zu   "
                               "Skipped attempts %zu",
                               c.excluded, c.missingRequired, c.expired, w.Failures());
            if (ImGui::Button("New measurement"))
            {
                command.kind = Kind::Reset;
                m_Selected = {};
                m_IssuesOnly = false;
            }
            DescribeItem(layout, "New measurement");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(std::max(100.0f, ImGui::GetContentRegionAvail().x - 130));
            ImGui::InputTextWithHint("##Path", "Automatic .json in current directory",
                                     m_Path.data(), m_Path.size());
            DescribeItem(layout, "Measurement file");
            ImGui::SameLine();
            if (ImGui::Button("Export JSON"))
            {
                command.kind = Kind::Export;
                command.path = m_Path.data();
            }
            DescribeItem(layout, "Export JSON");
            const bool split = ImGui::GetContentRegionAvail().x >= 850;
            if (split)
            {
                ImGui::BeginChild("Distributions", {ImGui::GetContentRegionAvail().x * 0.52f, 0});
            }
            const auto previous = m_Selected;
            DrawRanks(summary, m_Selected, layout, view.limits.independent);
            if (previous != m_Selected)
            {
                m_IssuesOnly = false;
            }
            if (split)
            {
                ImGui::EndChild();
                ImGui::SameLine();
                ImGui::BeginChild("Member", {0, 0}, 0, ImGuiWindowFlags_HorizontalScrollbar);
            }
            const auto issue = [&](const p::Sample& row)
            {
                const auto missing = [](p::Availability state, bool required)
                {
                    return state != p::Availability::Available &&
                           (required || state != p::Availability::NotSelected);
                };
                return !row.Eligible() || row.Pending() ||
                       missing(row.sceneGraph.state, w.Plan().requireSceneTime) ||
                       missing(row.outputGraph.state, w.Plan().requireOutputTime) ||
                       missing(row.work.state, w.Plan().requireWork) ||
                       (row.work.state == p::Availability::Available && !row.work.effective);
            };
            const auto& members = summary.snapshot->members;
            if (ImGui::Button(m_IssuesOnly ? "All members" : "Missing & excluded"))
            {
                m_IssuesOnly = !m_IssuesOnly;
                if (m_IssuesOnly)
                {
                    const auto first = std::find_if(members.begin(), members.end(), issue);
                    m_Selected = first == members.end() ? p::OperationKey{} : first->key;
                }
            }
            DescribeItem(layout, "Filter members");
            ImGui::SameLine();
            const auto preview = summary.Find(m_Selected) ? std::format("#{}", m_Selected.operation)
                                 : m_IssuesOnly           ? "No gaps"
                                                          : "Choose member";
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##Member", preview.c_str()))
            {
                for (const auto& item : members)
                {
                    if (m_IssuesOnly && !issue(item))
                    {
                        continue;
                    }
                    auto label =
                        std::format("#{}  {} / {}", item.key.operation, Name(item.sceneGraph.state),
                                    Name(item.outputGraph.state));
                    if (!view.limits.independent)
                    {
                        label += std::format(" / {}", Name(item.work.state));
                    }
                    if (ImGui::Selectable(label.c_str(), m_Selected == item.key))
                    {
                        m_Selected = item.key;
                    }
                    DescribeItem(layout, label.c_str());
                }
                ImGui::EndCombo();
            }
            DescribeItem(layout, "Measurement members");
            if (const auto* selected = summary.Find(m_Selected))
            {
                DrawMember(*selected);
                if (ImGui::CollapsingHeader("Identity and view"))
                {
                    detail::DrawIdentity(*selected, summary.snapshot->cutoff);
                }
            }
            else
            {
                ImGui::TextWrapped("Select a percentile or member to inspect its frozen record. "
                                   "Order: %s.",
                                   view.limits.independent ? "independent / output"
                                                           : "scene / output / work");
            }
            if (split)
            {
                ImGui::EndChild();
            }
        }
        return command;
    }
}
