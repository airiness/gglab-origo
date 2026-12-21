#include "SandboxProfile.h"
#include "ProfileDiagnostics.h"
#include "SandboxMeasurement.h"

#include <origo/app/ExecutionRun.h>
#include <origo/app/GraphProfile.h>
#include <origo/core/Require.h>
#include <origo/devtools/ProfilerPanel.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <thread>
#include <utility>
#include <imgui.h>

namespace origo::sandbox
{
    namespace
    {
        namespace p = profiling;
        namespace rg = rendergraph;
        namespace ui = devtools;
        using core::Require;
        using Json = nlohmann::json;
        using Mode = rg::TimingMode;
        using Role = ui::GraphRole;

        constexpr size_t kMembers = p::kDefaultMeasurementMembers;
        constexpr size_t kHistory = 256;
        // The previous operation is settled at the next reuse wait.
        constexpr size_t kPending = 1;
        constexpr auto kTimingBudget = app::GraphTimingBudget(kPending * p::Sample::kGraphs);
        // Leave room for both graphs between pressing and releasing a history row.
        constexpr size_t kRetainedPairs = 64;
        constexpr ui::GraphBudget kGraphBudget{kRetainedPairs * p::Sample::kGraphs,
                                               ui::GraphBudget::kDefaultBytes};
        constexpr auto kShutdownBudget = std::chrono::seconds(5);
        constexpr auto kPollInterval = std::chrono::milliseconds(1);

        constexpr p::Definition<> Scope(std::string_view name, std::string_view meaning)
        {
            return {{"sandbox", name, 1, p::Kind::Scope, "tick", meaning, "operation",
                     "host monotonic clock", p::Aggregation::Distribution, "CPU scopes enabled"}};
        }

        constexpr auto kOperation = Scope("operation", "Sandbox graph operation");
        constexpr auto kRecord = Scope("record", "Record graph commands");
        constexpr auto kSubmit = Scope("submit", "Submit graph commands");
        constexpr auto kUi = Scope("ui", "Build profiler panel");
        constexpr p::Definition<uint64_t> kDraws{
            {"sandbox", "draws", 1, p::Kind::Count, "draws", "Independent graph draw calls",
             "operation", "recorded commands", p::Aggregation::Sum, "graph submitted"}};
        constexpr p::Definition<uint64_t> kOutputDraws{
            {"sandbox", "output.draws", 1, p::Kind::Count, "draws", "Composite and menu draw calls",
             "operation", "recorded commands", p::Aggregation::Sum, "output submitted"}};

        constexpr auto kHostScopes = std::array{kOperation, kUi};
        constexpr auto kGraphScopes = std::array{kRecord, kSubmit};
        constexpr auto kCounters = std::array{kDraws, kOutputDraws};
        constexpr auto kRecording =
            app::ProfileRecordingBudget(kHostScopes.size(), kGraphScopes.size(), kCounters.size());

        struct StoredGraph
        {
            rg::GraphSnapshot plan;
            rg::GraphRunRecord run;
        };

        struct PassSelection
        {
            Role role;
            std::string name;
            size_t occurrence;
        };

        struct Channel
        {
            rg::CommandCounts counts;
            std::optional<rg::ExecutionObservation> observation;
            rg::TimingRequest timing;
            rg::TimingTarget target{};

            void Begin(rg::ExecutionIds& ids, uint64_t operation, p::Context cpu, p::ScopeId record,
                       p::ScopeId submit, Mode mode, const std::optional<PassSelection>& pass,
                       Role role)
            {
                counts = {};
                observation.emplace(
                    rg::ExecutionObservation{ids, operation, {}, &counts, cpu, record, submit});
                timing.decision = {};
                timing.targets = {};
                timing.mode = mode;
                if (mode == Mode::Selected)
                {
                    if (pass && pass->role == role)
                    {
                        target = {pass->name, pass->occurrence};
                        timing.targets = {&target, 1};
                    }
                    else
                    {
                        timing.mode = Mode::Off;
                    }
                }
            }
        };
    }

    uint64_t SandboxProfile::NowNs()
    {
        using namespace std::chrono;
        return static_cast<uint64_t>(
            duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
    }

    struct SandboxProfile::State
    {
        State(rhi::Device& device, bool diagnostics)
            : device(device), diagnostics(diagnostics), timings(device, kTimingBudget)
        {
            Require(!definitions.Rejected() &&
                        definitions.Entries().size() == kRecording.definitions,
                    "Invalid Sandbox metric catalog");
            session.Select({true, true});
            const auto capabilities = device.GetGraphicsQueue().GetTimestampCapabilities();
            const auto* clock = std::get_if<rhi::TimestampCapabilities>(&capabilities);
            gpu = clock && clock->Support() == rhi::TimestampSupport::Supported;
            panel.Show(ui::ProfilerDisplay::Compact);
        }

        rhi::Device& device;
        bool diagnostics;
        bool gpu = false;
        rg::ExecutionIds ids{app::NewExecutionRun()};
        p::Session session{ids.Run(), 1, kRecording.definitions, kRecording.scopes,
                           kRecording.counters};
        p::Dictionary& definitions = session.Definitions();
        p::ScopeId operation = definitions.Register<kOperation>();
        p::ScopeId record = definitions.Register<kRecord>();
        p::ScopeId submit = definitions.Register<kSubmit>();
        p::ScopeId uiScope = definitions.Register<kUi>();
        p::CounterId<uint64_t> draws = definitions.Register<kDraws>();
        p::CounterId<uint64_t> outputDraws = definitions.Register<kOutputDraws>();
        p::History history{
            ids.Run(), 1,
            app::ProfileHistoryBudget(kHistory, kPending, kMembers, app::kProfileBudgetBytes),
            definitions.Entries()};
        ui::ProfileInspection inspection{history, kGraphBudget};
        ui::ProfilerPanel panel;
        rg::GpuTimings timings;
        Channel primary{{}, {}, {timings, Mode::Off, {}, rg::TimingFallback::Skip}};
        Channel output{{}, {}, {timings, Mode::Off, {}, rg::TimingFallback::Skip}};
        p::Sample sample;
        p::Context cpu;
        std::optional<p::Scope> root;
        bool active = false;
        std::shared_ptr<StoredGraph> graph;
        p::Handle last;
        uint64_t step = 0, configuration = 1;
        std::optional<uint64_t> previous;
        std::optional<CaseColor> current;
        bool retain = false;
        bool recording = false;
        Mode mode = Mode::All;
        std::optional<Mode> nextMode;
        bool stop = false;
        std::optional<PassSelection> pass, nextPass;

        SandboxMeasurement measurement{device, history, app::kProfileBudgetBytes, diagnostics};
        bool showMeasure = false;

        bool Enabled() const { return recording || measurement.Active(); }

        ui::MeasurementLimits Limits() const
        {
            return {history,
                    kMembers,
                    gpu,
                    false,
                    false,
                    0,
                    {},
                    pass && pass->role == Role::Independent,
                    pass && pass->role == Role::Output,
                    true};
        }

        void Collect();
        void ReportOperation() const;
        void Advance(bool changed = false);
        void Apply(CaseColor color, rhi::Extent2D extent);
        bool Toolbar(bool& expand);
        void ApplyAction(ui::ProfilerAction action);
        void Control(const char* label) const;
    };

    SandboxProfile::SandboxProfile(rhi::Device& device, bool diagnostics)
        : m_State(std::make_unique<State>(device, diagnostics))
    {
    }

    SandboxProfile::~SandboxProfile()
    {
        // Exceptional exits may leave a submitted page. The queue retains its backing storage.
        m_State->root.reset();
        m_State->timings.Stop();
    }

    void SandboxProfile::State::Collect()
    {
        while (timings.Pending())
        {
            auto result = timings.Poll();
            if (!result)
            {
                break;
            }
            Require(app::DeliverTiming(history, last, device.GetGraphicsQueue(), *result, step,
                                       NowNs()),
                    "Unmatched Sandbox GPU timing delivery");
            if (diagnostics)
            {
                const auto* row = history.Find(last);
                Emit({{"event", "delivery"},
                      {"operation", result->key.operation},
                      {"graph", result->key.graph},
                      {"point", result->point->GetValue()},
                      {"workload", row->Workload()},
                      {"nextCase", current ? CaseName(CaseOf(*current)) : "paused"}});
            }
        }
    }

    void SandboxProfile::State::Advance(bool changed)
    {
        if (measurement.Advance(changed))
        {
            ++configuration;
        }
    }

    void SandboxProfile::State::Apply(CaseColor color, rhi::Extent2D extent)
    {
        // Clear's automatic red-to-cyan progression belongs to one case. An explicit
        // diagnostic variant change is a different workload.
        const bool changed =
            current && (CaseOf(*current) != CaseOf(color) ||
                        (CaseOf(color) == SandboxCase::Diagnostics && *current != color));
        current = color;
        Advance(changed || stop || nextMode.has_value());
        // The overlay already waited for the previous output or standalone graph.
        // Deliver through its original handle before this operation reuses the two pages.
        Collect();
        Require(!history.Pending() && !timings.Pending(),
                "Unsettled Sandbox operation after reuse wait");
        Advance();
        if (changed || stop || nextMode)
        {
            ++configuration;
            if (changed || stop)
            {
                inspection.CancelGraph();
                pass.reset();
                if (mode == Mode::Selected)
                {
                    mode = Mode::All;
                }
            }
            if (stop || nextMode)
            {
                recording = !stop;
                if (nextMode && !changed)
                {
                    mode = *nextMode;
                    pass = std::move(nextPass);
                }
                nextPass.reset();
                nextMode.reset();
                stop = false;
            }
        }
        if (measurement.HasCommand() &&
            measurement.Prepare(Limits(), CaseOf(color), extent, changed))
        {
            ++configuration;
        }
    }

    bool SandboxProfile::NeedsStartTime() const
    {
        // The operational start precedes the reuse wait. Apply the requests only after
        // that wait, when the previous operation can be collected safely.
        const auto& s = *m_State;
        return s.measurement.Starting() ||
               (!s.stop && (s.recording || s.nextMode ||
                            (s.measurement.Active() && !s.measurement.Stopping())));
    }

    void SandboxProfile::Begin(CaseColor color, rhi::Extent2D extent, bool inspect,
                               uint64_t startNs)
    {
        auto& s = *m_State;
        ++s.step;
        s.Apply(color, extent);
        if (!s.Enabled())
        {
            s.previous.reset();
            return;
        }
        s.sample = {};
        auto& row = s.sample;
        row.key = {s.ids.Run(), 1, s.ids.Next()};
        row.step = s.step;
        row.configuration = s.configuration;
        row.width = extent.width;
        row.height = extent.height;
        row.host.emplace();
        row.host->startNs = startNs;
        if (s.previous)
        {
            row.host->intervalNs = startNs - *s.previous;
        }
        s.previous = startNs;
        const auto label = std::format("{} / {}", CaseName(CaseOf(color)), ColorName(color));
        Require(label.size() < row.workload.size(), "Sandbox label too long");
        std::ranges::copy(label, row.workload.begin());
        const auto request = s.inspection.BeginGraph();
        s.retain = inspect || request == Role::Independent;
        s.cpu = s.session.Begin(row.key.operation);
        s.root.emplace(s.cpu, [&]() noexcept { return s.operation; });
        const auto mode =
            s.measurement.Active() ? app::GraphTimingMode(s.measurement.Timing()) : s.mode;
        s.primary.Begin(s.ids, row.key.operation, s.cpu, s.record, s.submit, mode, s.pass,
                        Role::Independent);
        s.output.Begin(s.ids, row.key.operation, s.cpu, s.record, s.submit, mode, s.pass,
                       Role::Output);
        s.active = true;
    }

    rg::RecordingOptions SandboxProfile::Options(bool output)
    {
        auto& s = *m_State;
        if (!s.root)
        {
            return {};
        }
        auto& channel = output ? s.output : s.primary;
        return {.timing = channel.timing.mode == Mode::Off ? nullptr : &channel.timing,
                .observation = &*channel.observation};
    }

    void SandboxProfile::PrepareGraph(const rg::ExecutionPlan& plan)
    {
        auto& s = *m_State;
        if (s.root && s.retain)
        {
            s.graph = std::make_shared<StoredGraph>(StoredGraph{rg::SnapshotGraph(plan, {}), {}});
        }
    }

    void SandboxProfile::Independent(rg::ExecutionBatch& batch, rhi::SyncPoint point,
                                     const rg::ImportSnapshot& background)
    {
        auto& s = *m_State;
        if (!s.root)
        {
            return;
        }
        auto& row = s.sample;
        app::DescribeGraph(row.sceneGraph, *s.primary.observation, s.primary.timing);
        Require(s.device.GetGraphicsQueue().Owns(point) &&
                    point.GetValue() == row.sceneGraph.id.point && background.ranges.size() == 1 &&
                    background.ranges.front().contentRevision,
                "Unverified independent graph producer");
        row.color = *background.ranges.front().contentRevision;
        row.attempt = p::Attempt::Submitted;
        row.draws = s.primary.counts.draws;
        if (s.graph)
        {
            std::move(batch).TransferRecording(s.graph->run, &s.graph->plan.synchronization);
        }
    }

    void SandboxProfile::EndCpu() noexcept
    {
        m_State->root.reset();
    }

    void SandboxProfile::FailAttempt() noexcept
    {
        try
        {
            Finish({});
        }
        catch (...)
        {
            // Preserve the original rendering failure, including on diagnostic OOM.
        }
    }

    void SandboxProfile::Finish(ui::GraphSource output, std::optional<rhi::AcquireStatus> skip)
    {
        auto& s = *m_State;
        if (!std::exchange(s.active, false))
        {
            return;
        }
        EndCpu();
        auto& row = s.sample;
        const bool submitted = output.recorded != nullptr;
        if (skip)
        {
            row.acquireSkip = *skip == rhi::AcquireStatus::NotReady    ? p::AcquireSkip::NotReady
                              : *skip == rhi::AcquireStatus::OutOfDate ? p::AcquireSkip::OutOfDate
                                                                       : p::AcquireSkip::Timeout;
        }
        else if (submitted)
        {
            app::DescribeGraph(row.outputGraph, *s.output.observation, s.output.timing);
            Require(output.recorded && output.recorded->point &&
                        s.device.GetGraphicsQueue().Owns(*output.recorded->point) &&
                        output.recorded->point->GetValue() == row.outputGraph.id.point,
                    "Unverified Sandbox output");
            row.producerPoint = row.sceneGraph.id.point;
            row.producerColor = row.color;
            row.presentation = p::Presentation::Pending;
        }
        else
        {
            // Preserve any real independent submission. A return image is never output.
            app::DescribeGraph(row.outputGraph, *s.output.observation, s.output.timing);
            if (!row.sceneGraph.id.point)
            {
                app::DescribeGraph(row.sceneGraph, *s.primary.observation, s.primary.timing);
                row.attempt = row.sceneGraph.attempt;
                s.graph.reset();
            }
        }
        // Both totals belong to the operation, outside the CPU scope tree.
        ORIGO_PROFILE_COUNTER(s.cpu, s.draws, row.draws);
        if (submitted)
        {
            ORIGO_PROFILE_COUNTER(s.cpu, s.outputDraws, s.output.counts.draws);
        }
        row.valid = row.CopyCpu(s.session.Finish().value()) && (submitted || skip);
        s.last = s.history.Append(row).value();
        const auto view = s.inspection.Preview(s.last);
        if (s.graph)
        {
            static_cast<void>(s.inspection.Publish(
                s.last, view.scene.key,
                {{s.graph, &s.graph->plan}, {s.graph, &s.graph->run}, sizeof(StoredGraph)}));
            s.graph.reset();
        }
        if (submitted)
        {
            static_cast<void>(s.inspection.Publish(s.last, view.output.key, std::move(output)));
        }
        s.inspection.FinishGraph(s.last);
        s.measurement.Observe(s.last);
        if (!submitted)
        {
            s.ReportOperation();
        }
    }

    void SandboxProfile::State::ReportOperation() const
    {
        if (!diagnostics)
        {
            return;
        }
        const auto published = inspection.Preview(last);
        const auto& row = *published.sample;
        Emit({{"event", "operation"},
              {"run", ids.Run()},
              {"operation", row.key.operation},
              {"workload", row.Workload()},
              {"configuration", row.configuration},
              {"startNs", row.host->startNs},
              {"independent", row.sceneGraph.id.graph},
              {"point", row.sceneGraph.id.point},
              {"output", row.outputGraph.id.graph},
              {"outputPoint", row.outputGraph.id.point},
              {"retained", published.scene.plan != nullptr},
              {"draws", row.draws},
              {"valid", row.Eligible()}});
    }

    void SandboxProfile::SettlePresentation(rhi::SyncPoint point,
                                            std::optional<rhi::PresentStatus> result)
    {
        auto& s = *m_State;
        const auto* row = LastOperation();
        if (row && row->presentation == p::Presentation::Pending)
        {
            const auto status =
                !result                                    ? p::Presentation::Failed
                : result == rhi::PresentStatus::Presented  ? p::Presentation::Presented
                : result == rhi::PresentStatus::Suboptimal ? p::Presentation::Suboptimal
                                                           : p::Presentation::OutOfDate;
            Require(s.device.GetGraphicsQueue().Owns(point) &&
                        row->outputGraph.id.point == point.GetValue() &&
                        s.history.Present(s.last, row->outputGraph.id, status),
                    "Stale presentation result");
            // JSON construction and output must stay outside the submit-to-Present handoff.
            s.ReportOperation();
        }
    }

    bool SandboxProfile::Pending() const
    {
        return m_State->timings.Pending() != 0;
    }

    void SandboxProfile::Boundary()
    {
        auto& s = *m_State;
        s.Advance(true);
        s.Collect();
        s.previous.reset();
        if (s.current)
        {
            ++s.configuration;
            s.current.reset();
        }
        s.measurement.CancelStart();
    }

    void SandboxProfile::Close()
    {
        auto& s = *m_State;
        s.measurement.Stop();
        s.Advance();
        s.inspection.CancelGraph();
        s.inspection.Live();
        const auto deadline = std::chrono::steady_clock::now() + kShutdownBudget;
        while (Pending())
        {
            s.Collect();
            if (Pending())
            {
                Require(std::chrono::steady_clock::now() < deadline,
                        "Sandbox timing shutdown timed out");
                std::this_thread::sleep_for(kPollInterval);
            }
        }
        Require(!s.history.Pending(), "Sandbox profile closed with pending output");
        if (s.diagnostics)
        {
            Emit({{"event", "settled"},
                  {"run", s.ids.Run()},
                  {"pending", s.history.Pending()},
                  {"timings", s.timings.Pending()},
                  {"rejected", s.history.Rejected()}});
        }
    }

    void SandboxProfile::State::Control(const char* label) const
    {
        if (diagnostics && ImGui::IsItemVisible())
        {
            const auto lo = ImGui::GetItemRectMin();
            const auto hi = ImGui::GetItemRectMax();
            Emit({{"event", "control"}, {"name", label}, {"rect", {lo.x, lo.y, hi.x, hi.y}}});
        }
    }

    const profiling::Sample* SandboxProfile::LastOperation() const
    {
        return m_State->history.Find(m_State->last);
    }

    void SandboxProfile::ToggleRecording()
    {
        auto& s = *m_State;
        if (s.Enabled())
        {
            s.stop = true;
            s.measurement.Stop();
        }
        else
        {
            s.nextMode = s.gpu ? Mode::All : Mode::Off;
        }
    }

    bool SandboxProfile::State::Toolbar(bool& expand)
    {
        const auto* label = Enabled() ? "Stop recording" : "Record";
        const bool toggle = ImGui::Button(label);
        Control(label);
        ImGui::SameLine();
        const bool back = showMeasure && panel.Display() == ui::ProfilerDisplay::Expanded;
        if (ImGui::Button(back ? "History" : "Measure"))
        {
            showMeasure = !back;
            expand = showMeasure;
        }
        Control(back ? "History" : "Measure");
        ImGui::SameLine();
        if (current)
        {
            ImGui::TextDisabled("%s", CaseName(CaseOf(*current)));
        }
        return toggle;
    }

    void SandboxProfile::State::ApplyAction(ui::ProfilerAction action)
    {
        using Kind = ui::ProfilerAction::Kind;
        if (action.kind == Kind::None)
        {
            return;
        }
        panel.Report(action.ApplySelection(inspection, Enabled()));
        if (action.kind == Kind::TimePass && !action.passName.empty() &&
            action.passName.size() < sample.sceneGraph.target.size())
        {
            nextMode = Mode::Selected;
            nextPass = PassSelection{action.role, std::move(action.passName), action.occurrence};
        }
    }

    void SandboxProfile::Draw()
    {
        auto& s = *m_State;
        if (!Visible())
        {
            return;
        }
        ORIGO_PROFILE_SCOPE(s.root ? s.cpu : p::Context{}, s.uiScope);
        bool expand = false;
        std::function<void()> drawMeasure;
        if (s.showMeasure)
        {
            drawMeasure = [&] { s.measurement.Draw(s.Limits()); };
        }
        s.ApplyAction(s.panel.Draw(
            &s.inspection,
            [&]
            {
                if (s.Toolbar(expand))
                {
                    ToggleRecording();
                }
            },
            s.Enabled(), drawMeasure));
        if (expand)
        {
            s.panel.Show(ui::ProfilerDisplay::Expanded);
        }
        if (s.diagnostics)
        {
            const auto view = s.inspection.Selected();
            const auto selected = s.panel.SelectedPass(view.scene.key);
            const auto output = s.panel.SelectedPass(view.output.key);
            Emit({{"event", "profile-ui"},
                  {"run", s.ids.Run()},
                  {"height", s.panel.BottomHeight()},
                  {"recording", s.Enabled()},
                  {"operation", view.handle.key.operation},
                  {"live", view.mode == ui::ProfileMode::Live},
                  {"retained", view.scene.plan != nullptr},
                  {"workload", view.sample ? view.sample->Workload() : std::string_view{}},
                  {"outputPass", output ? Json(*output) : Json(nullptr)},
                  {"point", view.scene.key.submission.point},
                  {"outputPoint", view.output.key.submission.point},
                  {"pass", selected ? Json(*selected) : Json(nullptr)}});
        }
    }

    void SandboxProfile::Toggle()
    {
        m_State->panel.Show(Visible() ? ui::ProfilerDisplay::Hidden : ui::ProfilerDisplay::Compact);
    }

    void SandboxProfile::CancelInput()
    {
        m_State->panel.CancelInput();
    }

    float SandboxProfile::BottomHeight() const
    {
        return Visible() ? m_State->panel.BottomHeight() : 0.0f;
    }

    float SandboxProfile::CompactWidth() const
    {
        return m_State->panel.CompactWidth();
    }

    bool SandboxProfile::Visible() const
    {
        return m_State->panel.Display() != ui::ProfilerDisplay::Hidden;
    }
}
