#include "WindowProfile.h"
#include "ViewerDiagnostics.h"
#include "WindowDiagnostics.h"

#include <algorithm>
#include <chrono>
#include <imgui.h>

namespace origo::viewer
{
    namespace
    {
        namespace rg = rendergraph;
        using Clock = std::chrono::steady_clock;
        using Json = nlohmann::json;

        const char* TimingStatus(const profiling::GpuRecord& graph)
        {
            using State = profiling::Availability;
            switch (graph.state)
            {
            case State::Pending:
                return "pending";
            case State::Available:
                return "timed";
            case State::InvalidIdentity:
                return "invalid identity";
            case State::ReadFailed:
                return profiling::GpuFailureName(graph.failure);
            case State::Unsupported:
                return "unsupported";
            case State::BudgetFull:
                return "budget full";
            case State::Rejected:
                switch (static_cast<rg::TimingIssue>(graph.issue))
                {
                case rg::TimingIssue::MissingPass:
                    return "missing pass";
                case rg::TimingIssue::LimitExceeded:
                    return "limit exceeded";
                case rg::TimingIssue::AllocationFailed:
                    return "allocation failed";
                default:
                    return "unavailable";
                }
            default:
                return "not timed";
            }
        }
    }

    void WindowProfile::DrawRecording(bool workEnabled)
    {
        using Mode = rg::TimingMode;
        const bool enabled = m_Profile && m_Profile->Enabled();
        if (ImGui::Button(enabled ? "Recording: on" : "Recording: off"))
        {
            m_DraftRecording = m_Profile ? m_Profile->Recording() : ViewerRecording{{true, true}};
            ImGui::OpenPopup("Record settings");
        }
        ReportControl(m_Diagnostics, "Recording");
        ImGui::SameLine();
        const bool showHistory =
            m_ShowMeasure && m_Profiler.Display() == devtools::ProfilerDisplay::Expanded;
        // The measurement export schema only represents direct geometry counts.
        ImGui::BeginDisabled(m_Mesh);
        if (ImGui::Button(showHistory ? "History" : "Measure"))
        {
            m_ShowMeasure = !showHistory;
            m_OpenMeasure = m_ShowMeasure;
        }
        ReportControl(m_Diagnostics, showHistory ? "History" : "Measure");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("v%llu  | Work %s", m_Profile ? m_Profile->Version() : 0,
                            workEnabled ? "on" : "off");
        if (m_Profile && ImGui::IsItemHovered())
        {
            const auto& config = m_Profile->Recording();
            ImGui::BeginTooltip();
            ImGui::Text("CPU scopes %s   Counters %s   GPU %s", config.cpu.scopes ? "on" : "off",
                        config.cpu.counters ? "on" : "off",
                        config.gpu == Mode::Off        ? "Off"
                        : config.gpu == Mode::Graph    ? "Graph"
                        : config.gpu == Mode::Selected ? "Selected"
                                                       : "All");
            const auto& records = m_Profile->Records();
            if (records.Size())
            {
                const auto& latest = *records.Find(records.At(records.Size() - 1));
                ImGui::Text("Published #%llu v%llu: %zu scopes, %zu counters", latest.key.operation,
                            latest.configuration, latest.scopeCount, latest.counterCount);
                const auto describe = [](const char* label, const profiling::GpuRecord& graph)
                { ImGui::Text("%s: %s, %zu passes", label, TimingStatus(graph), graph.count); };
                describe("Scene", latest.sceneGraph);
                describe("Output", latest.outputGraph);
            }
            ImGui::EndTooltip();
        }
        if (ImGui::BeginPopup("Record settings"))
        {
            auto& draft = m_DraftRecording;
            ImGui::TextUnformatted("Record from the next operation");
            ImGui::Checkbox("CPU scopes", &draft.cpu.scopes);
            ReportControl(m_Diagnostics, "CPU scopes");
            ImGui::SameLine();
            ImGui::Checkbox("Counters", &draft.cpu.counters);
            ReportControl(m_Diagnostics, "Counters");
            ImGui::TextUnformatted("GPU");
            for (const auto& [name, mode] : {std::pair{"Off", Mode::Off},
                                             {"Graph", Mode::Graph},
                                             {"Selected", Mode::Selected},
                                             {"All", Mode::All}})
            {
                ImGui::SameLine();
                if (ImGui::RadioButton(name, draft.gpu == mode))
                {
                    draft.gpu = mode;
                }
                ReportControl(m_Diagnostics, name);
            }
            if (draft.gpu == Mode::Selected)
            {
                const auto edit = [](const char* label, auto& name, auto& occurrence)
                {
                    if (ImGui::InputText(label, name.data(), name.size()))
                    {
                        occurrence.reset();
                    }
                    if (occurrence)
                    {
                        ImGui::TextDisabled("Occurrence %zu (edit to select all)", *occurrence);
                    }
                };
                edit("Scene pass", draft.scene, draft.sceneOccurrence);
                edit("Output pass", draft.output, draft.outputOccurrence);
                ImGui::TextDisabled("Exact names. Leave blank to skip a graph.");
            }
            ImGui::TextDisabled("Graph capture, probes and Work use separate scene controls.");
            ImGui::BeginDisabled(draft.gpu == Mode::Selected && !draft.scene[0] &&
                                 !draft.output[0]);
            if (ImGui::Button("Apply recording"))
            {
                m_PendingRecording = draft;
                ImGui::CloseCurrentPopup();
            }
            ReportControl(m_Diagnostics, "Apply recording");
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Stop"))
            {
                m_PendingRecording.emplace();
                ImGui::CloseCurrentPopup();
            }
            ReportControl(m_Diagnostics, "Stop");
            ImGui::EndPopup();
        }
    }

    float WindowProfile::Draw(uint64_t sequence, bool workEnabled, float availableHeight)
    {
        std::function<void()> measure;
        if (m_ShowMeasure && m_Profile)
        {
            measure = [this, sequence] { m_Measurement.Draw(*m_Profile, sequence); };
        }
        const auto action = m_Profiler.Draw(
            m_Inspection ? &*m_Inspection : nullptr, [this, workEnabled]
            { DrawRecording(workEnabled); }, CanRecordGraph(), measure, m_PacingLabel);
        if (m_OpenMeasure)
        {
            m_Profiler.Show(devtools::ProfilerDisplay::Expanded);
            m_OpenMeasure = false;
        }
        if (m_Inspection && action.kind != devtools::ProfilerAction::Kind::None)
        {
            ApplyAction(action);
        }
        if (m_Diagnostics && m_Profiler.Display() != devtools::ProfilerDisplay::Hidden)
        {
            ReportUi();
        }
        return m_DisplayMeasurement ? m_DisplayMeasurement->ToolHeight(availableHeight, m_Profiler)
                                    : availableHeight - m_Profiler.BottomHeight();
    }

    void WindowProfile::ApplyAction(const devtools::ProfilerAction& action)
    {
        using Kind = devtools::ProfilerAction::Kind;
        const bool measureCopy = m_Diagnostics && action.kind == Kind::Freeze;
        const auto start = measureCopy ? Clock::now() : Clock::time_point{};
        const auto result = action.ApplySelection(*m_Inspection, CanRecordGraph());
        if (measureCopy)
        {
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
            const auto selected = m_Inspection->Selected();
            Emit({{"event", "profile-freeze"},
                  {"operation", selected.handle.key.operation},
                  {"cutoff", selected.cutoff.position},
                  {"accepted", result.Accepted()},
                  {"copyNs", elapsed.count()},
                  {"bytes", result.required}});
        }
        if (action.kind == Kind::TimePass)
        {
            ViewerRecording config{m_Profile->Recording().cpu, rg::TimingMode::Selected};
            const bool output = action.role == devtools::GraphRole::Output;
            auto& target = output ? config.output : config.scene;
            if (!action.passName.empty() && action.passName.size() < target.size())
            {
                std::ranges::copy(action.passName, target.begin());
                (output ? config.outputOccurrence : config.sceneOccurrence) = action.occurrence;
                m_PendingRecording = config;
            }
        }
        m_Profiler.Report(result);
    }

    void WindowProfile::ReportUi() const
    {
        const auto selected = m_Inspection ? m_Inspection->Selected() : devtools::ProfileView{};
        const auto pass = [&](const auto& graph)
        {
            const auto index = m_Profiler.SelectedPass(graph.key);
            return index ? Json(*index) : Json(nullptr);
        };
        // Poll precedes Begin. Deliveries from this step onward were not visible
        // to the selection shortcut, even if shutdown later settles the same rows.
        Emit({{"event", "profile-ui"},
              {"step", m_Profile ? m_Profile->Step() : 0},
              {"run", selected.handle.key.run},
              {"sceneNs", selected.sample && selected.sample->sceneGraph.state ==
                                                 profiling::Availability::Available
                              ? Json(selected.sample->sceneGraph.graph.nanoseconds)
                              : Json(nullptr)},
              {"sequence", selected.sample ? selected.sample->sequence : 0},
              {"tracked", m_Profiler.TrackedPass()},
              {"popup", ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)},
              {"sceneRetained", selected.scene.plan != nullptr},
              {"height", m_Profiler.BottomHeight()},
              {"recording", m_Profile && m_Profile->Enabled()},
              {"version", m_Profile ? m_Profile->Version() : 0},
              {"selection", selected.mode == devtools::ProfileMode::Live   ? "Live"
                            : selected.mode == devtools::ProfileMode::Hold ? "Hold"
                                                                           : "Freeze"},
              {"operation", selected.handle.key.operation},
              {"scenePass", pass(selected.scene)},
              {"outputPass", pass(selected.output)},
              {"sceneGraph", selected.scene.key.submission.graph},
              {"outputGraph", selected.output.key.submission.graph},
              {"history", m_Profile ? m_Profile->Records().Size() : 0}});
    }
}
