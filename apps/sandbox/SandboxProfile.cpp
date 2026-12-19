#include "SandboxProfile.h"

#include <origo/app/GraphProfile.h>
#include <origo/app/MeasurementReport.h>
#include <origo/core/Require.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <iostream>
#include <random>
#include <thread>
#include <imgui.h>
#include <nlohmann/json.hpp>

namespace origo::sandbox
{
    namespace
    {
        namespace p = profiling;
        namespace rg = rendergraph;
        namespace ui = devtools;
        using core::Require;
        using Json = nlohmann::json;
        using Command = ui::MeasurementCommand::Kind;
        using Mode = rg::TimingMode;
        using Role = ui::GraphRole;

        constexpr size_t kMembers = 300;
        constexpr size_t kHistory = 256;
        constexpr size_t kBytes = 64 * 1024 * 1024;
        constexpr size_t kGraphs = 2; // One independent graph and its composite per operation.
        constexpr uint32_t kScopeDefinitions = 4;
        constexpr uint32_t kScopeSlots =
            2 + kGraphs * 2; // Operation, UI, record and submit per graph.
        constexpr uint32_t kCounters = kGraphs;
        // Each operation can append, settle presentation and receive one delivery per graph.
        constexpr size_t kChanges = kHistory * (2 + kGraphs);
        constexpr size_t kRecords =
            1 + p::kMaxScopes + p::kMaxCounters + kGraphs * p::kMaxTimedPasses + 3;
        constexpr p::HistoryBudget kBudget{kHistory,   1,          kMembers + 1,      kChanges,
                                           kBytes / 2, kBytes / 2, kHistory* kRecords};
        // Leave room for both graphs between pressing and releasing a history row.
        constexpr ui::GraphBudget kGraphBudget{128, 8 * 1024 * 1024};
        constexpr rg::TimingBudget kTimingBudget{
            kGraphs, app::kGraphMarkers, kGraphs* app::kGraphMarkers * sizeof(uint64_t), kGraphs};

        uint64_t NewRun()
        {
            static std::atomic<uint64_t> next{[]
                                              {
                                                  std::random_device random;
                                                  return (static_cast<uint64_t>(random()) << 32) |
                                                         random() | uint64_t{1};
                                              }()};
            return next.fetch_add(1);
        }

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

        struct StoredGraph
        {
            rg::GraphSnapshot plan;
            rg::GraphRunRecord run;
        };

        struct Channel
        {
            rg::CommandCounts counts;
            std::optional<rg::ExecutionObservation> observation;
            rg::TimingRequest timing;
            rg::TimingTarget target{};

            void Begin(rg::ExecutionIds& ids, uint64_t operation, p::Context cpu, p::ScopeId record,
                       p::ScopeId submit, Mode mode, const std::optional<ui::ProfilerAction>& pass,
                       bool output)
            {
                counts = {};
                observation.emplace(
                    rg::ExecutionObservation{ids, operation, {}, &counts, cpu, record, submit});
                timing.decision = {};
                timing.targets = {};
                timing.mode = mode;
                if (mode == Mode::Selected)
                {
                    if (pass && (pass->role == Role::Output) == output)
                    {
                        target = {pass->passName, pass->occurrence};
                        timing.targets = {&target, 1};
                    }
                    else
                    {
                        timing.mode = Mode::Off;
                    }
                }
            }
        };

        Mode Timing(p::TimingDetail mode)
        {
            switch (mode)
            {
            case p::TimingDetail::Off:
                return Mode::Off;
            case p::TimingDetail::Graph:
                return Mode::Graph;
            case p::TimingDetail::All:
                return Mode::All;
            case p::TimingDetail::Selected:
                return Mode::Selected;
            }
            std::terminate();
        }

        const char* Name(Mode mode)
        {
            switch (mode)
            {
            case Mode::Off:
                return "cpu";
            case Mode::Graph:
                return "graph";
            case Mode::All:
                return "all";
            case Mode::Selected:
                return "selected";
            }
            std::terminate();
        }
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
            session.Select({true, true});
            const auto capabilities = device.GetGraphicsQueue().GetTimestampCapabilities();
            const auto* clock = std::get_if<rhi::TimestampCapabilities>(&capabilities);
            gpu = clock && clock->Support() == rhi::TimestampSupport::Supported;
            panel.Show(ui::ProfilerDisplay::Compact);
        }

        rhi::Device& device;
        bool diagnostics;
        bool gpu = false;
        rg::ExecutionIds ids{NewRun()};
        p::Session session{ids.Run(), 1, kScopeDefinitions + kCounters, kScopeSlots, kCounters};
        p::Dictionary& definitions = session.Definitions();
        p::ScopeId operation = definitions.Register<kOperation>();
        p::ScopeId record = definitions.Register<kRecord>();
        p::ScopeId submit = definitions.Register<kSubmit>();
        p::ScopeId uiScope = definitions.Register<kUi>();
        p::CounterId<uint64_t> draws = definitions.Register<kDraws>();
        p::CounterId<uint64_t> outputDraws = definitions.Register<kOutputDraws>();
        p::History history{ids.Run(), 1, kBudget, definitions.Entries()};
        ui::ProfileInspection inspection{history, kGraphBudget};
        ui::ProfilerPanel panel;
        rg::GpuTimings timings;
        Channel primary{{}, {}, {timings, Mode::Off, {}, rg::TimingFallback::Skip}};
        Channel output{{}, {}, {timings, Mode::Off, {}, rg::TimingFallback::Skip}};
        p::Sample sample;
        p::Context cpu;
        std::optional<p::Scope> root;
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
        std::optional<ui::ProfilerAction> pass, nextPass;

        ui::MeasurementPanel measure{ui::MeasurementSettings{p::Anchor::Independent}};
        ui::MeasurementCommand command;
        ui::MeasurementSettings settings;
        std::optional<p::MeasurementWindow> window;
        std::optional<p::MeasurementSummary> review;
        std::string message;
        bool showMeasure = false;
        uint64_t firstWarmup = 0, firstMember = 0;
        SandboxCase measuredCase{};
        rhi::Extent2D measuredExtent{};

        bool Measuring() const { return window && !review; }
        bool Enabled() const { return recording || Measuring(); }

        void Emit(Json event) const { std::cout << "ORIGO_SANDBOX " << event.dump() << std::endl; }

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
        void Export();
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
        if (!Measuring())
        {
            return;
        }
        if (!window->Collect(NowNs() / 1'000'000))
        {
            if (command.kind == Command::Stop)
            {
                window->Stop();
            }
            else if (changed)
            {
                window->ConfigurationChanged();
            }
            else
            {
                return;
            }
        }
        review.emplace(p::AnalyzeMeasurement(*window));
        ++configuration;
        if (diagnostics)
        {
            Emit({{"event", "review"},
                  {"run", ids.Run()},
                  {"case", CaseName(measuredCase)},
                  {"members", window->Size()},
                  {"attempts", window->Attempts()},
                  {"firstMember", firstMember},
                  {"firstWarmup", firstWarmup},
                  {"success", review->Success()},
                  {"pending", review->coverage.expired},
                  {"cutoff", review->snapshot->cutoff.position}});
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
        if (command.kind == Command::Reset && review)
        {
            review.reset();
            window.reset();
            message.clear();
        }
        if (command.kind == Command::Export && review)
        {
            Export();
        }
        if (command.kind == Command::Start && !window)
        {
            const auto& s = command.settings;
            if (changed)
            {
                message = "Case changed. Confirm the new workload and start again.";
            }
            else if (const auto* reason = Limits().Refusal(s))
            {
                message = reason;
            }
            else
            {
                try
                {
                    window.emplace(
                        history,
                        p::WindowPlan{static_cast<size_t>(s.members), static_cast<size_t>(s.warmup),
                                      static_cast<size_t>(s.attempts),
                                      NowNs() / 1'000'000 + static_cast<uint64_t>(s.deadlineMs),
                                      s.anchor, s.requireScene, s.requireOutput, false});
                    settings = s;
                    measuredCase = CaseOf(color);
                    measuredExtent = extent;
                    firstWarmup = firstMember = 0;
                    message.clear();
                    ++configuration;
                }
                catch (const std::exception& error)
                {
                    message = error.what();
                }
            }
        }
        command = {};
    }

    bool SandboxProfile::NeedsStartTime() const
    {
        // The operational start precedes the reuse wait. Apply the requests only after
        // that wait, when the previous operation can be collected safely.
        const auto& s = *m_State;
        return s.command.kind == Command::Start ||
               (!s.stop &&
                (s.recording || s.nextMode || (s.Measuring() && s.command.kind != Command::Stop)));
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
        const auto mode = s.Measuring() ? Timing(s.settings.timing) : s.mode;
        s.primary.Begin(s.ids, row.key.operation, s.cpu, s.record, s.submit, mode, s.pass, false);
        s.output.Begin(s.ids, row.key.operation, s.cpu, s.record, s.submit, mode, s.pass, true);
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
        ORIGO_PROFILE_COUNTER(s.cpu, s.draws, row.draws);
        if (s.graph)
        {
            std::move(batch).TransferRecording(s.graph->run, &s.graph->plan.synchronization);
        }
    }

    void SandboxProfile::Finish(ui::GraphSource output, std::optional<rhi::AcquireStatus> skip)
    {
        auto& s = *m_State;
        if (!s.root)
        {
            return;
        }
        auto& row = s.sample;
        if (skip)
        {
            row.acquireSkip = *skip == rhi::AcquireStatus::NotReady    ? p::AcquireSkip::NotReady
                              : *skip == rhi::AcquireStatus::OutOfDate ? p::AcquireSkip::OutOfDate
                                                                       : p::AcquireSkip::Timeout;
        }
        else
        {
            app::DescribeGraph(row.outputGraph, *s.output.observation, s.output.timing);
            Require(output.recorded && output.recorded->point &&
                        s.device.GetGraphicsQueue().Owns(*output.recorded->point) &&
                        output.recorded->point->GetValue() == row.outputGraph.id.point,
                    "Unverified Sandbox output");
            row.producerPoint = row.sceneGraph.id.point;
            row.producerColor = row.color;
            row.presentation = p::Presentation::Pending;
            ORIGO_PROFILE_COUNTER(s.cpu, s.outputDraws, s.output.counts.draws);
        }
        s.root.reset();
        row.valid = row.CopyCpu(s.session.Finish().value());
        s.last = s.history.Append(row).value();
        const auto view = s.inspection.Preview(s.last);
        if (s.graph)
        {
            static_cast<void>(s.inspection.Publish(
                s.last, view.scene.key,
                {{s.graph, &s.graph->plan}, {s.graph, &s.graph->run}, sizeof(StoredGraph)}));
            s.graph.reset();
        }
        if (!skip)
        {
            static_cast<void>(s.inspection.Publish(s.last, view.output.key, std::move(output)));
        }
        s.inspection.FinishGraph(s.last);
        if (s.Measuring() && !s.window->Collect(NowNs() / 1'000'000))
        {
            s.window->Observe(s.last);
            if (!s.firstWarmup && s.window->Warmed())
            {
                s.firstWarmup = row.key.operation;
            }
            if (!s.firstMember && s.window->Size())
            {
                s.firstMember = row.key.operation;
            }
        }
        if (skip)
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
        if (s.command.kind == Command::Start)
        {
            s.command = {};
            s.message = "Window changed. Confirm settings before starting.";
        }
    }

    void SandboxProfile::Close()
    {
        auto& s = *m_State;
        if (s.Measuring())
        {
            s.command.kind = Command::Stop;
            s.Advance();
        }
        s.inspection.CancelGraph();
        s.inspection.Live();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (Pending())
        {
            s.Collect();
            if (Pending())
            {
                Require(std::chrono::steady_clock::now() < deadline,
                        "Sandbox timing shutdown timed out");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        Require(!s.history.Pending(), "Sandbox profile closed with pending output");
        if (s.diagnostics)
        {
            s.Emit({{"event", "settled"},
                    {"run", s.ids.Run()},
                    {"pending", s.history.Pending()},
                    {"timings", s.timings.Pending()},
                    {"rejected", s.history.Rejected()}});
        }
    }

    void SandboxProfile::State::Export()
    {
        try
        {
            const auto start = NowNs();
            const auto& cutoff = review->snapshot->cutoff;
            const auto name = command.path.empty() ? std::format("origo-sandbox-{}-{}.json",
                                                                 cutoff.run, cutoff.position)
                                                   : command.path;
            const auto path = std::filesystem::absolute(std::u8string(name.begin(), name.end()));
            Require(path.extension() == ".json", "Choose a new .json file");
            const auto& adapter = device.GetAdapterInfo();
            const bool vulkan =
                device.GetBindlessInfo()->strategy == rhi::BindlessStrategy::VulkanMutableV1;
            Json details = Json::object();
            for (const auto& detail : adapter.backendDetails)
            {
                details[detail.label] = detail.value;
            }
            Json info{{"adapter", {{"name", adapter.name}, {"details", details}}},
                      {"backend", vulkan ? "vulkan" : "d3d12"},
                      {"binding", vulkan ? "VulkanMutableV1" : "D3d12DirectV1"},
                      {"configuration", ORIGO_BUILD_CONFIGURATION}};
            if (adapter.driver)
            {
                info["adapter"]["driver"] = {{"name", adapter.driver->name},
                                             {"info", adapter.driver->info}};
            }
            const Json workload{{"event", "sandbox-window"},
                                {"case", CaseName(measuredCase)},
                                {"extent", {measuredExtent.width, measuredExtent.height}},
                                {"firstWarmup", std::to_string(firstWarmup)},
                                {"firstMember", std::to_string(firstMember)}};
            const bool success = app::WriteMeasurementReport(
                path, *window,
                {"sandbox", Name(Timing(settings.timing)), info, workload, kBytes,
                 static_cast<uint32_t>(settings.deadlineMs)});
            const auto ns = NowNs() - start;
            const auto utf8 = path.u8string();
            const std::string display(utf8.begin(), utf8.end());
            message = std::format("Saved {} ({:.2f} ms)", display, static_cast<double>(ns) * 1e-6);
            if (diagnostics)
            {
                Emit({{"event", "export"},
                      {"success", success},
                      {"path", display},
                      {"exportNs", ns}});
            }
        }
        catch (const std::exception& error)
        {
            message = std::format("Export failed: {}", error.what());
            if (diagnostics)
            {
                Emit({{"event", "export-error"}, {"reason", message}});
            }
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
            if (s.Measuring())
            {
                s.command.kind = Command::Stop;
            }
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
        ui::SelectionResult result;
        switch (action.kind)
        {
        case Kind::Live:
            inspection.Live();
            break;
        case Kind::Hold:
            result = inspection.Hold(action.handle);
            break;
        case Kind::ResumeHold:
            result = inspection.ResumeHold();
            break;
        case Kind::Freeze:
            result = inspection.Freeze();
            break;
        case Kind::RecordGraph:
            if (Enabled())
            {
                if (inspection.Selected().mode == ui::ProfileMode::Live)
                {
                    result = inspection.Hold(action.handle);
                }
                if (result.Accepted())
                {
                    inspection.RequestGraph(action.role);
                }
            }
            break;
        case Kind::CancelGraph:
            inspection.CancelGraph();
            break;
        case Kind::TimePass:
            if (!action.passName.empty() &&
                action.passName.size() < sample.sceneGraph.target.size())
            {
                nextMode = Mode::Selected;
                nextPass = std::move(action);
            }
            break;
        case Kind::None:
            return;
        }
        panel.Report(result);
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
            drawMeasure = [&]
            {
                const auto selected = s.measure.Selected();
                auto intent = s.measure.Draw({s.Limits(), s.window ? &*s.window : nullptr,
                                              s.review ? &*s.review : nullptr, s.firstWarmup,
                                              s.firstMember, s.message},
                                             [&](const char* name) { s.Control(name); });
                if (intent.kind != Command::None)
                {
                    s.command = std::move(intent);
                }
                if (s.diagnostics && s.review && s.measure.Selected() != selected)
                {
                    if (const auto* member = s.review->Find(s.measure.Selected()))
                    {
                        s.Emit({{"event", "member"},
                                {"operation", member->key.operation},
                                {"workload", member->Workload()},
                                {"point", member->sceneGraph.id.point}});
                    }
                }
            };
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
            s.Emit({{"event", "profile-ui"},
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
