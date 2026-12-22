#include "../ProfilerDetails.h"
#include "HistoryReads.h"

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
    namespace rg = origo::rendergraph;
    using State = p::Availability;

    constexpr p::Entry Counter(std::string_view key, std::string_view source)
    {
        return {{"render", key, 2, p::Kind::Count, "items", "Test count", "operation", source,
                 p::Aggregation::Sum, "when recorded"},
                p::ValueType::Unsigned};
    }

    constexpr std::array kDictionary{Counter("work.instanceSlots", "work"),
                                     Counter("publication.instanceUploads", "publication"),
                                     Counter("raster.draws", "raster"),
                                     Counter("graph.passes", "graph"),
                                     Counter("output.passes", "output"),
                                     Counter("draws", "recorded commands"),
                                     Counter("custom", "unknown source")};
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
        gpu.stage = p::TimestampStage::AllCommands;
        gpu.validBits = 8;
        gpu.nanosecondsPerTick = 2;
        gpu.ticksPerSecond = 1; // Inactive, would put one tick outside the host bound.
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
        auto malformed = Example();
        malformed.scopeCount = p::kMaxScopes + 1;
        Require(!AnalyzeCpu(malformed).validTree, "Oversized CPU tree accepted");
        malformed.scopeCount = 2;
        malformed.scopes[0].begin = 999;
        const auto invalid = AnalyzeCpu(malformed);
        Require(!invalid.validTree && invalid.begin == 110 && invalid.end == 150,
                "Invalid root changed the bounds of the usable scopes");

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
        gpu.stage = p::TimestampStage::EndOfPipe;
        gpu.ticksPerSecond = 1'000'000'000;
        gpu.nanosecondsPerTick = 1000;
        gpu.graph.end = kLarge + 2;
        Require(AnalyzeQueue(gpu, false).value().ticks == 2, "Ignored the end-of-pipe stage");
        gpu.stage = p::TimestampStage::Unknown;
        Require(!AnalyzeQueue(gpu, false), "Guessed a missing timestamp stage");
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
        const auto pin = tests::CountReads(history, reader);
        const auto& range = history.Summary().tracks[kTrackCount];
        Require(history.First() == 1 && history.At(range.low).handle == zero && range.high == 3 &&
                    range.gap && pin.points >= records.Size(),
                "Pinning during eviction moved the history or hid a missing value");
        Require(!tests::CountReads(history, reader).points, "Idle pin reprojected the history");
        sample.counters[1].definition = 0;
        append(uint64_t{100});
        const auto update = tests::CountReads(history, reader);
        Require(update.points == 1 && range.latest == 3 && !OperationCounter(sample, 0),
                "A duplicate counter was pinned or the full history was scanned");
        sample.counterCount = 1;
        sample.counters[0].scope = 0;
        Require(!OperationCounter(sample, 0), "Scope-local value became an operation total");
        for (uint32_t i = 1; i <= kMaxPins; ++i)
        {
            history.ToggleCounter(i);
        }
        Require(history.Tracks() == kTrackCount + kMaxPins, "Counter pins exceeded their limit");
        history.ToggleCounter(0);
        history.Refresh(reader);
        Require(history.Pins().front() == 1 &&
                    history.Summary().tracks[kTrackCount].high == kAbsent,
                "Unpinning retained the previous track's values");
        p::History next(8, 1, budget);
        ProfileInspection newReader(next, {});
        history.Refresh(newReader);
        Require(history.Pins().empty(), "Dictionary-local pins survived a new run");
    }

    void CheckPassTrack()
    {
        using enum MatchState;
        constexpr size_t kBytes = 1024 * 1024;
        p::History records(7, 1, {6, 2, 1, 32, kBytes, kBytes, 512}, kDictionary);
        ProfileInspection reader(records, {});
        ProfilerHistory history;
        auto s = Example();
        auto& gpu = s.sceneGraph;
        gpu.target = {'A'};
        s.outputGraph = gpu; // Same numeric submission and local indices, different role.
        s.outputGraph.passes[1].body.nanoseconds = 99;
        const auto append = [&]
        {
            ++s.key.operation;
            ++s.step;
            return reader.Preview(records.Append(s).value());
        };
        const auto first = append();
        const auto target = IdentifyPass(first, GraphRole::Scene, 2).value();
        const auto output = IdentifyPass(first, GraphRole::Output, 2).value();
        Require(target.occurrence == 1 && target.occurrenceCount == 2 &&
                    ResolvePass(first, target).nanoseconds == 40 &&
                    ResolvePass(first, output).nanoseconds == 99,
                "Role or same-name occurrence was ignored");
        history.Refresh(reader);
        history.TrackPass(target);
        ++gpu.id.graph;
        gpu.passes[1].index = 5;
        const auto reordered = append();
        Require(ResolvePass(reordered, target).index == 5 &&
                    !IdentifyPass(reordered, GraphRole::Scene, 2),
                "Track followed a local index");
        gpu.passes[1].kind = 2;
        Require(ResolvePass(append(), target).state == Ambiguous, "Changed kind matched");
        gpu.passes[1].kind = 1;
        gpu.count = 1;
        Require(ResolvePass(append(), target).state == Missing, "Lost occurrence matched");
        gpu.count = 3;
        gpu.passes[2] = {{'A'}, 7, 2, 1, {172, 180, 16}};
        Require(ResolvePass(append(), target).state == Ambiguous, "Changed multiplicity matched");
        gpu.count = 0;
        gpu.actual = p::TimingDetail::Graph;
        auto untimed = append();
        Require(ResolvePass(untimed, target).state == Unknown, "Total proved a pass was missing");
        rg::GraphSnapshot plan;
        plan.passes = {
            {"A", rg::PassKind::Compute}, {"B", rg::PassKind::Copy}, {"A", rg::PassKind::Compute}};
        untimed.scene.plan = &plan;
        Require(ResolvePass(untimed, target).state == Untimed, "Untimed pass was lost");
        history.Refresh(reader);
        const auto& range = history.Summary().tracks[history.PassTrack()];
        Require(range.gap && range.latest == 1 && history.At(1).match.index == 5 &&
                    history.At(2).match.state == Ambiguous && history.At(3).match.state == Missing,
                "Ambiguous or unavailable pass plotted as zero");
        ++s.scene;
        Require(ResolvePass(append(), target).state == Missing, "Crossed scene boundary");
        --s.scene;
        gpu.count = 1;
        gpu.passes[0] = gpu.passes[1];
        gpu.passes[0].occurrenceCount = 3;
        gpu.actual = p::TimingDetail::Selected;
        gpu.targetOccurrence = 1;
        Require(ResolvePass(append(), target).state == Ambiguous,
                "Selected timing hid a new duplicate");
        s.scene = s.sequence = s.revision = 0;
        s.workCapacity.reset();
        s.work = {};
        s.workload = {'A'};
        gpu = s.outputGraph;
        gpu.passes[1].body = {151, 171, 40};
        const auto independent = append();
        const auto primary = IdentifyPass(independent, GraphRole::Independent, 2).value();
        const auto tracked = IdentifyPass(independent, GraphRole::Output, 2).value();
        Require(!IdentifyPass(independent, GraphRole::Scene, 2) &&
                    ResolvePass(independent, primary).nanoseconds == 40 &&
                    ResolvePass(independent, tracked).nanoseconds == 99,
                "Same-name independent and output timings were interchanged");
        s.workload = {'B'};
        const auto other = append();
        Require(ResolvePass(other, primary).state == Missing &&
                    ResolvePass(other, tracked).state == Missing,
                "Same-name passes crossed workloads");
        auto stale = other;
        stale.scene.key = independent.scene.key;
        const auto current = IdentifyPass(other, GraphRole::Independent, 2).value();
        Require(!IdentifyPass(stale, GraphRole::Independent, 2) &&
                    ResolvePass(stale, current).state == Unknown &&
                    ResolvePass(other, current).nanoseconds == 40,
                "A previous operation supplied the current pass timing");
        s.workload = {'A'};
        gpu.passes[1].index = 6;
        const auto returned = append();
        Require(ResolvePass(returned, primary).index == 6 &&
                    ResolvePass(returned, tracked).index == 2,
                "Returning to a workload lost its occurrence or reused the wrong role");
        history.TrackPass({});
        history.Refresh(reader);
        Require(history.Tracks() == kTrackCount, "Pass track survived clearing");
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
        float width = 1000;
        std::string_view pacing;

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
            ImGui::SetNextWindowSize({width, 600});
            ImGui::Begin("Execution test", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoNavInputs);
            ImGui::LogToClipboard(0);
            ProfilerAction action;
            details.Draw(view, history, action, {}, false, pacing);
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

    void CheckLinkedDetails()
    {
        Fixture ui;
        auto& s = ui.sample;
        ui.view.mode = ProfileMode::Hold;
        ui.view.scene.state = GraphRetention::NotRequested;
        s.sceneGraph.barriers = {3, 4, 6};
        ui.details.Locate(ui.view.scene.key, 2);
        ui.Frame();
        ui.Frame();
        ui.Expect("Body [151, 171)");
        ui.Expect("Graph not requested");
        ui.Expect("base 3   resolved 4   recorded 6");
        ui.Expect("Totals only");
        rg::GraphSnapshot plan;
        plan.passes = {
            {"A", rg::PassKind::Compute}, {"B", rg::PassKind::Copy}, {"A", rg::PassKind::Compute}};
        rg::GraphRunRecord run;
        run.passes = {0, 1, 2};
        run.commands.push_back({2, "Consume work", std::array<uint32_t, 3>{4, 2, 1}});
        ui.view.scene.state = GraphRetention::Retained;
        ui.view.scene.plan = &plan;
        ui.view.scene.recorded = &run;
        ui.details.Locate(ui.view.scene.key, 2);
        ui.Frame();
        ui.Expect("Dispatch Consume work   4 x 2 x 1");
        ui.Expect("Body [151, 171)");
        ui.width = 610;
        ui.Frame();
        ui.Expect("Inspect graph");
        ui.Click(40, 60);
        ui.Expect("GPU times");
        ui.Expect("Dispatch Consume work");
        ui.Click(40, 60);
        ui.Expect("Body [151, 171)");
        ui.width = 1000;
        ui.details.Locate(ui.view.scene.key, 1);
        ui.Frame();
        ui.Expect("[1] B   Found, not timed");
        s.outputGraph = s.sceneGraph;
        s.outputGraph.passes[1].body = {151, 165, 28};
        ui.view.output.key.submission = s.outputGraph.id;
        ui.details.Locate(ui.view.output.key, 2);
        ui.Frame();
        ui.Frame();
        ui.Expect("Body [151, 165)");
        Require(ui.details.Selected(ui.view.scene.key) == 1 &&
                    ui.details.Selected(ui.view.output.key) == 2,
                "Role-local selection crossed graphs");
        ui.details.Locate(ui.view.scene.key, 2);
        ui.Frame();
        ui.Frame();
        ui.Expect("Body [151, 171)");
        s.sceneGraph.state = State::Pending;
        s.sceneGraph.target = {'A'};
        ui.Frame();
        ui.Expect("[2] A   Pending");
        s.sceneGraph.state = State::ReadFailed;
        ui.Frame();
        ui.Expect("[2] A   Timing failed");
        s.sceneGraph.state = State::NotSelected;
        ui.Frame();
        ui.Expect("[2] A   Found, not timed");
        ui.Expect("Dispatch Consume work");
        run.passes.pop_back();
        ui.Frame();
        ui.Expect("[2] A   Not executed");
        ++ui.view.scene.key.submission.graph;
        ui.Frame();
        Require(!ui.details.Selected(ui.view.scene.key),
                "Graph replacement inherited a local index");
    }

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
        ui.Expect("Event Wait 3.000 us");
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
        commands.passes = {0, 1, 2};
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
        ui.Expect("Recorded commands");
        ui.Expect("Other");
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
        s.workCapacity = 0;
        ui.Frame();
        ui.Expect("capacity 0");
        ui.Expect("effective 0");
        ui.Expect("intersection yes   scene time / effective item n/a");
        snapshot.members.push_back(s);
        s.workCapacity.reset();
        s.detailed = true;
        s.work.state = State::BudgetFull;
        ui.Frame();
        ui.Expect("Work BudgetFull");
        ui.Expect("capacity auto   |   detailed");
        ui.Expect("counts unknown");
        ui.Expect("excluded   scene time intersection no");
        snapshot.members.push_back(s);
        s.work.state = State::FailedValidation;
        s.work.evidence = false;
        ui.Frame();
        ui.Expect("counts unknown");
        s.work.evidence = true;
        ui.Frame();
        ui.Expect("Diagnostic values only");
        ui.Expect("excluded   scene time intersection no");
        snapshot.members.push_back(s);
        s.work.evidence = false;
        s.detailed = false;
        s.work.state = State::Pending;
        ui.Frame();
        ui.Expect("capacity auto   |   statistics");
        s.work.state = State::NotSelected;
        ui.Frame();
        ui.Expect("capacity n/a   |   not requested");
        const auto coverage = p::Summarize(snapshot, {4, 0, 4, 10});
        Require(coverage.scene == 3 && coverage.work == 2 && coverage.joint == 2 &&
                    coverage.nonzeroWork == 1 && coverage.excluded == 1,
                "Statistics disagree with Work details");
        ui.Click(355, kTabs);
        ui.Expect("Frame pacing   unknown");
        ui.Expect("Host Interval  unavailable");
        ui.Expect("Event Wait (no queue target)");
        ui.pacing = "Fixed Rate  30 Hz";
        s.host->intervalNs = 34'567'890;
        ui.Frame();
        ui.Expect("Fixed Rate  30 Hz");
        ui.Expect("Host Interval  34.568 ms  (34567890 ns)");
        ui.pacing = "Uncapped";
        ui.Frame();
        ui.Expect("Frame pacing   Uncapped");
        Require(ui.text.find(" Hz") == std::string::npos, "Uncapped retained a rate");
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
    CheckPassTrack();
    const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> context(
        ImGui::CreateContext(), ImGui::DestroyContext);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1000, 600};
    io.Fonts->Build();
    CheckDetails();
    CheckLinkedDetails();
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
