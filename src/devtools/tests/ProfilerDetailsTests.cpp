#include "../ProfilerDetails.h"

#include <origo/core/Require.h>
#include <origo/profiling/MeasurementWindow.h>

#include <imgui.h>

#include <algorithm>
#include <iostream>

namespace
{
    using namespace origo::devtools;
    using namespace origo::devtools::detail;
    using origo::core::Require;
    namespace p = origo::profiling;
    using State = p::Availability;

    constexpr p::Entry Counter(std::string_view key, std::string_view source)
    {
        return {{"render", key, 2, p::Kind::Count, "items", "Test count", "operation", source,
                 p::Aggregation::Sum, "when recorded"},
                p::ValueType::Unsigned};
    }

    constexpr std::array kDictionary{
        Counter("work.instanceSlots", "work"),
        Counter("publication.instanceUploads", "publication"), Counter("raster.draws", "raster"),
        Counter("graph.passes", "graph"), Counter("output.passes", "output")};
    constexpr uint64_t kLarge = (uint64_t{1} << 53) + 1;

    p::Sample Example()
    {
        p::Sample s;
        s.key = {7, 1, 12};
        s.attempt = p::Attempt::Submitted;
        s.step = 5;
        s.scene = 4;
        s.sequence = 8;
        s.revision = 6;
        s.color = s.producerColor = 19;
        s.producerPoint = 27;
        s.width = 640;
        s.height = 480;
        s.presentation = p::Presentation::Presented;
        s.host.emplace();
        s.host->eventWait = {1, 3000};
        s.host->poll = {2, 500};
        s.host->profileDelivery = {2, 120};
        s.sampling = {true, true};
        s.ticksPerSecond = 1'000'000;
        s.scopeCount = 4;
        s.scopes[0] = {10, p::kNoScope, 100, 240, 90};
        s.scopes[1] = {11, 0, 110, 150};
        s.scopes[2] = {12, 0, 160, 210, 10};
        s.scopes[3] = {13, 2, 170, 180};
        s.reuseWaitPoint = 17;
        s.counterCount = kDictionary.size();
        for (uint32_t i = 0; i < kDictionary.size(); ++i)
        {
            s.counters[i] = {i, p::kNoScope, uint64_t{i}};
        }
        s.counters[0].value = kLarge;
        s.counters[1].value = p::Unavailable::Overflow;
        auto& gpu = s.sceneGraph;
        gpu.id = {11, 45, 27, 1, 1};
        gpu.attempt = p::Attempt::Submitted;
        gpu.state = State::Available;
        gpu.actual = gpu.requested = p::TimingDetail::Selected;
        gpu.page = 1;
        gpu.generation = 4;
        gpu.domain = 9;
        gpu.validBits = 8;
        gpu.nanosecondsPerTick = 2;
        gpu.upperBoundNs = 400;
        gpu.graph = {100, 190, 180};
        gpu.count = 2;
        gpu.passes[0] = {{'A'}, 0, 0, 1, {107, 118, 22}};
        gpu.passes[1] = {{'A'}, 2, 1, 1, {151, 171, 40}};
        s.outputGraph.id = {12, 46, 28, 1, 1};
        s.outputGraph.attempt = p::Attempt::Submitted;
        s.outputGraph.requested = p::TimingDetail::Selected;
        s.outputGraph.state = State::Rejected;
        s.outputGraph.issue = static_cast<uint32_t>(origo::rendergraph::TimingIssue::MissingPass);
        s.workCapacity = 8;
        s.work = {State::Available, 6, 25, 25, 25, 8, 17};
        return s;
    }

    void CheckTiming()
    {
        auto s = Example();
        const auto tree = AnalyzeCpu(s);
        Require(tree.validTree && tree.rows[0].elapsed == 140 && tree.rows[0].self == 50 &&
                    tree.rows[2].self == 40 && tree.rows[3].self == 10,
                "Nested wait was subtracted twice");
        --s.scopeCount;
        Require(!AnalyzeCpu(s).rows[2].self && AnalyzeCpu(s).rows[0].self == 50,
                "Missing wait left an apparently complete parent");
        s.scopes[2].begin = 149;
        Require(!AnalyzeCpu(s).validTree, "Overlapping siblings accepted");

        auto& gpu = s.sceneGraph;
        const auto list = AnalyzeQueue(gpu, false).value();
        const auto sorted = AnalyzeQueue(gpu, true).value();
        Require(list.ticks == 90 && list.bodies[0].ticks == 11 && list.bodies[0].offset == 7 &&
                    list.bodies[1].ticks == 20 && list.bodies[1].offset == 51 &&
                    list.uncovered == 59 && gpu.passes[sorted.bodies[0].ordinal].index == 2 &&
                    sorted.bodies[1].ordinal == 0 && sorted.uncovered == list.uncovered,
                "Recorded order, sparse pass indices or uncovered time changed");
        std::swap(gpu.passes[0].body.end, gpu.passes[1].body.end);
        Require(!AnalyzeQueue(gpu, true), "Swapped interval ends were accepted");
        gpu.count = 0;
        gpu.graph = {253, 2, 10};
        Require(AnalyzeQueue(gpu, false).value().uncovered == 5, "Lost wrap on graph-only sample");
        gpu.upperBoundNs = 512;
        Require(!AnalyzeQueue(gpu, false), "Ambiguous full wrap accepted");
        gpu.validBits = 64;
        gpu.graph = {kLarge, kLarge + 1, 2};
        Require(AnalyzeQueue(gpu, false).value().ticks == 1,
                "Converted raw timestamps before subtraction");
        gpu.graph.end = kLarge;
        Require(AnalyzeQueue(gpu, false).value().ticks == 0, "Lost a zero interval");
        gpu.nanosecondsPerTick = 0;
        Require(!AnalyzeQueue(gpu, false), "Invalid clock was accepted");
    }

    void CheckPins()
    {
        constexpr size_t kBytes = 1024 * 1024;
        const p::HistoryBudget budget{3, 2, 1, 16, kBytes, kBytes, 128};
        p::History records(7, 1, budget, kDictionary);
        ProfileInspection reader(records, {});
        ProfilerHistory history;
        auto sample = Example();
        const auto append = [&](p::CounterValue value)
        {
            ++sample.step;
            ++sample.key.operation;
            sample.counters[0].value = value;
            return records.Append(sample).value();
        };
        append(kLarge);
        const auto zero = append(uint64_t{0});
        append(p::Unavailable::Overflow);
        history.Refresh(reader);
        history.ToggleCounter(0);
        append(uint64_t{18});
        history.Refresh(reader);
        const auto& range = history.Summary().tracks[TrackCount];
        Require(history.First() == 1 && history.At(range.low).handle == zero && range.high == 3 &&
                    range.gap && history.Counts().rebuilt,
                "Pinning during eviction moved the history or hid a missing value");
        history.Refresh(reader);
        Require(!history.Counts().points, "Idle pin reprojected the history");
        sample.counters[1].definition = 0;
        append(uint64_t{100});
        history.Refresh(reader);
        Require(history.Counts().points == 1 && range.latest == 3 && !OperationCounter(sample, 0),
                "A duplicate counter was pinned or the full history was scanned");
        sample.counterCount = 1;
        sample.counters[0].scope = 0;
        Require(!OperationCounter(sample, 0), "Scope-local value became an operation total");
        for (uint32_t i = 1; i <= kMaxPins; ++i)
        {
            history.ToggleCounter(i);
        }
        Require(history.Tracks() == kTrackCapacity, "Counter pins exceeded their limit");
        history.ToggleCounter(0);
        history.Refresh(reader);
        Require(history.Pins().front() == 1 && history.Summary().tracks[TrackCount].high == kAbsent,
                "Unpinning retained the previous track's values");
        p::History next(8, 1, budget);
        ProfileInspection newReader(next, {});
        history.Refresh(newReader);
        Require(history.Pins().empty(), "Dictionary-local pins survived a new run");
    }

    // Capture the actual ImGui text, including output from the selected tab, without using
    // the system clipboard or exposing test-only controls in the panel.
    struct Fixture
    {
        p::Sample sample = Example();
        ProfileView view;
        ProfilerDetails details;
        ProfilerHistory history;
        std::string text;

        Fixture()
        {
            view.sample = &sample;
            view.handle.key = sample.key;
            view.definitions = kDictionary;
            view.scene.key = {sample.key, GraphRole::Scene, sample.sceneGraph.id};
            view.output.key = {sample.key, GraphRole::Output, sample.outputGraph.id};
            auto& platform = ImGui::GetPlatformIO();
            platform.Platform_ClipboardUserData = &text;
            platform.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* value)
            {
                *static_cast<std::string*>(ImGui::GetPlatformIO().Platform_ClipboardUserData) =
                    value;
            };
            Frame();
            Frame();
        }

        ProfilerAction Frame()
        {
            text.clear();
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize({1000, 600});
            ImGui::Begin("Execution test", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoNavInputs);
            ImGui::LogToClipboard(0);
            ProfilerAction action;
            details.Draw(view, history, action);
            ImGui::LogFinish();
            ImGui::End();
            ImGui::Render();
            return action;
        }

        ProfilerAction Click(float x, float y)
        {
            auto& io = ImGui::GetIO();
            io.AddMousePosEvent(x, y);
            Frame();
            io.AddMouseButtonEvent(0, true);
            const auto down = Frame();
            io.AddMouseButtonEvent(0, false);
            Frame();
            Frame();
            return down;
        }

        void Expect(std::string_view part) const
        {
            if (text.find(part) == std::string::npos)
            {
                std::cerr << "Missing: " << part << "\nActual:\n" << text << '\n';
                throw std::runtime_error("Incorrect execution details");
            }
        }
    };

    void CheckDetails()
    {
        Fixture ui;
        auto& s = ui.sample;
        ui.Expect("Scene 4:8 r6");
        ui.Expect("Color 19 @ 27");
        ui.Expect("Output 46 @ 28");
        ui.Expect("frame slot reuse at graphics point 17");
        ui.Expect("140.000 us");
        ui.Expect("50.000 us");
        ui.Expect("event wait 3.000 us");
        s.scopes[2].complete = false;
        ++s.diagnostics.droppedScopes;
        ui.Frame();
        ui.Expect("Incomplete decomposition");
        ui.Expect("50.000 us");

        // Coordinates use the default ImGui font, a 1000 px window and a single tab row.
        constexpr float kTabs = 38;
        ui.Click(75, kTabs);
        ui.Expect("90 ticks");
        ui.Expect("uncovered 59 ticks");
        origo::rendergraph::GraphRunRecord commands;
        commands.commands.resize(3);
        commands.commands[1].pass = commands.commands[2].pass = 2;
        ui.view.scene.recorded = &commands;
        const auto action = ui.Click(90, 94);
        Require(action.kind == ProfilerAction::Kind::Hold && action.handle == ui.view.handle,
                "Live pass did not hold its operation on press");
        ui.view.mode = ProfileMode::Hold;
        ui.Expect("Body [107, 118)");
        ui.Expect("Pass commands 1   whole graph commands 3");
        ui.Click(110, 60);
        ui.Expect("Recorded order");
        ui.Expect("Body [107, 118)");
        ui.Click(35, 60);
        ui.Expect("List");
        ui.Expect("Body [107, 118)");
        ui.Click(156, kTabs);
        ui.Expect("Requested Selected   actual Off   Rejected");
        ui.Expect("missing pass");
        ui.Click(230, kTabs);
        ui.Expect("RenderScene");
        ui.Expect("GPU Scene");
        ui.Expect("Geometry");
        ui.Expect("RenderGraph / Scene totals");
        ui.Expect("RenderGraph / Output totals");
        ui.Expect("9007199254740993 items");
        ui.Expect("Overflow");
        ui.Click(20, 80);
        ui.Expect("Pinned 1/");
        ui.Click(100, 60);
        Require(ui.history.Pins().empty(), "Clear pins left a track");

        ui.Click(287, kTabs);
        ui.Expect("capacity 8");
        ui.Expect("Requested 25   effective 8   dropped 17");
        ui.Expect("eligible   scene time intersection yes");
        ui.Expect("22.500 ns");
        p::Snapshot snapshot;
        snapshot.members.push_back(s);
        s.work.effective = 0;
        s.work.dropped = 25;
        ui.Frame();
        ui.Expect("effective 0");
        ui.Expect("intersection yes   scene time / effective item n/a");
        snapshot.members.push_back(s);
        s.work.state = State::BudgetFull;
        ui.Frame();
        ui.Expect("Work BudgetFull");
        ui.Expect("counts unknown");
        ui.Expect("excluded   scene time intersection no");
        snapshot.members.push_back(s);
        s.work.state = State::FailedValidation;
        ui.Frame();
        ui.Expect("Diagnostic values only");
        ui.Expect("excluded   scene time intersection no");
        snapshot.members.push_back(s);
        const auto coverage = p::Summarize(snapshot, {4, 0, 4, 10});
        Require(coverage.scene == 3 && coverage.work == 2 && coverage.joint == 2 &&
                    coverage.nonzeroWork == 1 && coverage.excluded == 1,
                "Statistics disagree with Work details");
        ui.Click(355, kTabs);
        ui.Expect("decode + delivery");
        ui.Expect("120 ns");
        ui.Click(430, kTabs);
        ui.Expect("Imports color 19 from scene 4:8 at point 27");
        ui.Expect("View 640 x 480");
        s.producerPoint = 9;
        ui.Frame();
        ui.Expect("Producer not verified");
        s.producerPoint = 27;
        s.presentation = p::Presentation::Pending;
        ui.Frame();
        ui.Expect("Present pending");
        s.presentation = p::Presentation::OutOfDate;
        ui.Frame();
        ui.Expect("Output 46 @ 28");
        ui.Expect("OutOfDate");
        s.presentation = p::Presentation::NoOutput;
        s.outputGraph = {};
        s.acquireSkip = p::AcquireSkip::NotReady;
        ui.Frame();
        ui.Expect("Acquire NotReady");
        Require(ui.text.find("Output 46") == std::string::npos, "Reused the last output");
        s.scene = 0;
        s.sceneGraph.id.point = 0;
        s.attempt = s.sceneGraph.attempt = p::Attempt::Cancelled;
        ui.Frame();
        ui.Expect("Cancelled");
        Require(ui.text.find("Color 19") == std::string::npos, "Cancellation showed a color");
    }
}

int main()
try
{
    CheckTiming();
    CheckPins();
    const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(
        ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1000, 600};
    io.Fonts->Build();
    CheckDetails();
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
