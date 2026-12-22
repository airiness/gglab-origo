#include <origo/devtools/MeasurementPanel.h>
#include <origo/devtools/ProfilerPanel.h>

#include "HistoryReads.h"

#include <origo/core/Require.h>

#include <imgui.h>

#include <iostream>

namespace
{
    using namespace origo::devtools;
    using namespace origo::devtools::detail;
    using origo::core::Require;
    namespace p = origo::profiling;
    using State = p::Availability;
    using Kind = ProfilerAction::Kind;

    p::HistoryBudget Budget(size_t size)
    {
        constexpr size_t kBytes = 128 * 1024 * 1024;
        return {size, 16, 1, 32, kBytes, kBytes, size * 32};
    }

    p::Sample Frame(uint64_t step)
    {
        p::Sample frame;
        frame.key = {7, 1, step * 5};
        frame.step = step;
        frame.host.emplace();
        frame.host->startNs = step * 10'000'000 + (step > 2 ? 500'000'000 : 0);
        if (step > 1)
        {
            frame.host->intervalNs = 10'000'000;
        }
        frame.scopeCount = 1;
        frame.ticksPerSecond = 1000;
        frame.scopes[0] = {0, p::kNoScope, 0, step};
        frame.sceneGraph.id = {1, step, 2 * step, 1, 1};
        frame.outputGraph.id = {2, step, 2 * step + 1, 1, 1};
        return frame;
    }

    void CheckTimeOrigin()
    {
        p::History records(7, 1, Budget(6));
        ProfileInspection reader(records, {});
        ProfilerHistory history;
        constexpr uint64_t start = uint64_t{1} << 60;
        auto frame = Frame(1);
        frame.host->startNs = start;
        Require(records.Append(frame).has_value(), "Missing first sample");
        history.Refresh(reader);
        Require(history.Coordinate(0, true) == 0, "Absolute clock escaped into plot coordinates");
        frame = Frame(3);
        frame.host->startNs = start + 1;
        Require(records.Append(frame).has_value(), "Missing step after gap");
        history.Refresh(reader);
        std::array<ProfileBucket, 2> pixels;
        history.Plot(true, -0.5, 1.5, pixels);
        Require(history.Coordinate(1, true) == 1 && history.Nearest(1, true) == 1 &&
                    pixels[1].tracks[Cpu].gap && pixels[1].EndsWithValue(Cpu) &&
                    !pixels[1].EndsWithValue(Scene),
                "One-nanosecond step or valid tail was lost at high uptime");
    }

    void CheckDelivery()
    {
        p::History records(7, 1, Budget(6));
        ProfileInspection reader(records, {});
        ProfilerHistory history;
        std::array<p::Handle, 4> handles;
        for (size_t i = 0; i < handles.size(); ++i)
        {
            auto frame = Frame(i + 1);
            frame.sceneGraph.state = frame.outputGraph.state = State::Pending;
            frame.work.state = i == 3 ? State::BudgetFull : State::Pending;
            handles[i] = records.Append(frame).value();
        }
        history.Refresh(reader);
        auto scene = records.Find(handles[1])->sceneGraph;
        scene.state = State::Available;
        scene.graph.nanoseconds = 7'000'000;
        auto output = records.Find(handles[2])->outputGraph;
        output.state = State::Available;
        output.graph.nanoseconds = 2'000'000;
        p::WorkRecord work{State::Available};
        work.requested = 25;
        work.effective = 0;
        work.dropped = 25;
        Require(
            records.DeliverGpu(handles[2], true, output) &&
                records.DeliverWork(handles[0], records.Find(handles[0])->sceneGraph.id, work) &&
                records.DeliverGpu(handles[1], false, scene),
            "Delivery failed");
        const auto delivered = tests::CountReads(history, reader);
        constexpr size_t kAges[] = {0, 0, 0, 2, 1, 3, 3, 3};
        constexpr double kValues[] = {10, 4, 0, 7, 2, 25, 0, 25};
        for (size_t t = 0; t < kTrackCount; ++t)
        {
            const auto& row = history.At(history.Summary().tracks[t].latest);
            Require(row.handle == handles[3 - kAges[t]] &&
                        history.At(3).step - row.step == kAges[t] && row.values[t] == kValues[t],
                    "Summary joined unrelated executions");
        }
        Require(history.At(3).states[Requested] == State::BudgetFull &&
                    history.At(3).states[Scene] == State::Pending &&
                    history.At(0).states[Output] == State::Pending && delivered.points == 3,
                "Delivery replaced a newer observation");
        std::array<ProfileBucket, 10> timed;
        history.Plot(true, 0, 600'000'000, timed);
        Require(timed[0].tracks[Scene].high == 1 && !timed[5].coverage &&
                    timed[8].tracks[Output].low == 2,
                "Host axis collapsed a stall");
        for (size_t i = 5; i <= 32; ++i)
        {
            Require(records.Append(Frame(i)).has_value(), "Could not roll history");
        }
        const auto rebuilt = tests::CountReads(history, reader);
        Require(rebuilt.points == records.Size() && history.Find(handles[0]) == kAbsent &&
                    history.At(0).step == 27,
                "Lost cursor did not rebuild at the current cutoff");
        const auto idle = tests::CountReads(history, reader);
        Require(!idle.changes && !idle.points, "Idle refresh reread the history");
    }

    void CheckBuckets(size_t capacity)
    {
        p::History records(7, 1, Budget(capacity));
        ProfileInspection reader(records, {});
        ProfilerHistory history;
        for (size_t step = 1; step <= capacity; ++step)
        {
            auto frame = Frame(step);
            frame.sceneGraph.state = step == 4 ? State::TimedOut : State::Available;
            frame.sceneGraph.graph.nanoseconds = step == 3 ? 0 : step == 5 ? 90'000'000 : 2'000'000;
            Require(records.Append(frame).has_value(), "Append failed");
        }
        history.Refresh(reader);
        Require(records.Append(Frame(capacity + 1)).has_value(), "Wrap failed");
        const auto reads = tests::CountReads(history, reader);
        std::array<ProfileBucket, 32> pixels;
        const auto right = static_cast<double>(capacity) + 0.5;
        size_t nodes = 0;
        history.VisitBuckets(false, 0.5, right, pixels.size(),
                             [&](size_t, const ProfileBucket&) { ++nodes; });
        Require(reads.points == 1 && reads.changes == 2 && nodes >= pixels.size() &&
                    nodes < capacity,
                "Steady update scanned or copied the full history");
        std::cout << capacity << " entries, " << pixels.size() << " px: " << reads.changes
                  << " changes, " << reads.points << " projections, " << nodes << " plot nodes, "
                  << reads.changes * sizeof(p::Change) + reads.points * sizeof(ProfilePoint)
                  << " input bytes\n";
        history.Plot(false, 0.5, right, pixels);
        const auto& bucket = pixels.front();
        Require(bucket.tracks[Scene].gap && history.Hit(bucket, Scene, 0) == 2 &&
                    history.Hit(bucket, Scene, 90) == 4,
                "Compressed a missing value into a line or lost a source");
        history.Plot(false, 2, 6, pixels);
        Require(pixels[0].tracks[Scene].low == 2 && pixels[8].tracks[Scene].high == kAbsent &&
                    history.At(pixels[16].tracks[Scene].high).handle == records.At(3),
                "Zoom lost peak identity");
    }
    void CheckMeasurement()
    {
        auto budget = Budget(16);
        budget.pins = 300;
        p::History history(7, 1, budget);
        MeasurementSettings settings;
        MeasurementLimits limits{history, 300, true, true, false, 96, 8, false, false};
        Require(!limits.Refusal(settings), "Valid plan refused");
        limits.independent = true;
        Require(limits.Refusal(settings), "Independent host accepted Scene anchor");
        settings.anchor = p::Anchor::Independent;
        Require(!limits.Refusal(settings), "Independent graph refused");
        limits.independent = false;
        Require(limits.Refusal(settings), "Viewer accepted independent anchor");
        settings.anchor = p::Anchor::Scene;
        limits.gpu = false;
        Require(limits.Refusal(settings), "Unmet GPU requirement accepted");
        limits.gpu = true;
        settings.timing = p::TimingDetail::Selected;
        Require(limits.Refusal(settings), "Missing selected target accepted");
        settings.timing = p::TimingDetail::Off;
        Require(limits.Refusal(settings), "Required GPU channel disabled");
        settings.requireScene = false;
        settings.requireWork = true;
        limits.work = false;
        Require(limits.Refusal(settings), "Unavailable work accepted");
        limits.work = true;
        settings.members = 301;
        Require(limits.Refusal(settings), "Oversized window accepted");
        settings.members = 300;
        settings.attempts = 301;
        Require(limits.Refusal(settings), "Insufficient attempts accepted");

        // Force eviction from the live history, with ties and different sets of missing rows.
        p::MeasurementWindow window(history, {300, 0, 300, 15});
        for (size_t i = 1; i <= 300; ++i)
        {
            auto row = Frame(i);
            row.sequence = i;
            row.sceneGraph.state = i == 2 || i == 3 ? State::Unsupported : State::Available;
            row.sceneGraph.graph = {10, 20, 10};
            row.work = {State::Available, i, 1, 1, 1, 1};
            if (i >= 3 && i <= 7)
            {
                row.work = {State::BudgetFull};
            }
            if (i == 9)
            {
                row.work.effective = 0;
            }
            window.Observe(history.Append(row).value());
        }
        Require(window.Collect(10), "Fixture did not settle");
        const auto summary = p::AnalyzeMeasurement(window);
        Require(!summary.Success() && summary.sceneNs.count == 298 &&
                    summary.effectiveItems.count == 295 && summary.coverage.joint == 294 &&
                    summary.sceneNsPerEffectiveItem.count == 293,
                "Incorrect measurement denominators");

        MeasurementPanel panel;
        auto& io = ImGui::GetIO();
        std::string message;
        PanelLayout layout;
        MeasurementView view{limits, &window, &summary, 0, 5, message};
        MeasurementCommand command;
        const auto frame = [&](std::string_view name)
        {
            ImVec2 center{-1, -1};
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize({1000, 450});
            ImGui::Begin("Measurement");
            command = panel.Draw(view, name.empty() ? nullptr : &layout);
            ImGui::End();
            ImGui::Render();
            if (!name.empty())
            {
                for (const auto& item : layout)
                {
                    if (item.name == name)
                    {
                        Require(center.x < 0, "Layout retained an old frame");
                        const auto [x0, y0, x1, y1] = item.rect;
                        center = {(x0 + x1) / 2, (y0 + y1) / 2};
                    }
                }
            }
            return center;
        };
        const auto press = [&](const char* name)
        {
            frame("");
            const auto point = frame(name);
            Require(point.x >= 0 && point.y >= 0, "Missing measurement control");
            io.AddMousePosEvent(point.x, point.y);
            frame("");
            io.AddMouseButtonEvent(0, true);
            frame("");
        };
        const auto release = [&]
        {
            io.AddMouseButtonEvent(0, false);
            frame("");
        };
        const auto click = [&](const char* name)
        {
            press(name);
            release();
        };
        click("Scene ns P50");
        Require(panel.Selected() == Frame(151).key, "P50 lost tie order");
        click("Scene ns P95");
        Require(panel.Selected() == Frame(286).key, "P95 lost tie order");
        click("Scene ns Max");
        Require(panel.Selected() == Frame(300).key, "Max did not select the last tied member");
        click("Items P50");
        Require(panel.Selected() == Frame(153).key, "Work distribution used scene denominator");
        click("Filter members");
        const auto* gap = summary.Find(panel.Selected());
        Require(gap && gap->sequence == 2 && gap->sceneGraph.state == State::Unsupported,
                "Missing record did not survive eviction");
        click("New measurement");
        using Command = MeasurementCommand::Kind;
        Require(command.kind == Command::Reset && !panel.Selected().operation,
                "Reset retained the previous review member");

        // The selected pass can disappear between pressing Start and releasing the button.
        panel = MeasurementPanel(
            {.anchor = p::Anchor::Independent, .timing = p::TimingDetail::Selected});
        view.window = nullptr;
        view.review = nullptr;
        view.limits.independent = true;
        view.limits.work = false;
        view.limits.selectedScene = true;
        press("Start measurement");
        view.limits.selectedScene = false;
        release();
        Require(command.kind == Command::None, "Started without the required independent pass");
        view.limits.selectedScene = true;
        frame("");
        Require(command.kind == Command::None, "Restoring the target replayed a stale Start");
        click("Start measurement");
        Require(command.kind == Command::Start &&
                    command.settings.anchor == p::Anchor::Independent &&
                    command.settings.timing == p::TimingDetail::Selected &&
                    command.settings.requireScene && !command.settings.requireWork,
                "Fresh independent Start lost its requirements");
    }

    void CheckSelection()
    {
        p::History records(7, 1, Budget(3));
        ProfileInspection reader(records, {});
        const auto first = records.Append(Frame(1)).value();
        const auto second = records.Append(Frame(2)).value();
        ProfilerAction action{Kind::RecordGraph, first};
        action.role = GraphRole::Output;
        using Stage = GraphRequest::Stage;
        Require(action.ApplySelection(reader, false).Accepted() &&
                    reader.Request().stage == Stage::Idle && reader.Selected().handle == second,
                "Stopped recording requested a graph or moved the selection");
        Require(action.ApplySelection(reader, true).Accepted() &&
                    reader.Request().stage == Stage::Pending &&
                    reader.Request().role == GraphRole::Output &&
                    reader.Selected().handle == first &&
                    reader.Selected().mode == ProfileMode::Hold,
                "Graph request lost the source of the click");
        action.kind = Kind::CancelGraph;
        Require(action.ApplySelection(reader, false).Accepted() &&
                    reader.Request().stage == Stage::Cancelled,
                "Could not cancel pending graph after stopping");
        action.kind = Kind::Freeze;
        Require(action.ApplySelection(reader, false).Accepted() &&
                    reader.Selected().mode == ProfileMode::Freeze,
                "Could not freeze the selection");
        action.kind = Kind::ResumeHold;
        Require(action.ApplySelection(reader, false).Accepted() &&
                    reader.Selected().handle == first &&
                    reader.Selected().mode == ProfileMode::Hold,
                "Resume lost the original selection");
        action.kind = Kind::Live;
        Require(action.ApplySelection(reader, false).Accepted() &&
                    reader.Selected().handle == second,
                "Live did not resume at latest publication");
        action.kind = Kind::RecordGraph;
        action.handle = {};
        Require(!action.ApplySelection(reader, true).Accepted() &&
                    reader.Request().stage != Stage::Pending && reader.Selected().handle == second,
                "Failed hold still requested a graph");
    }

    p::Sample IndependentFrame(uint64_t step, char workload)
    {
        auto sample = Frame(step);
        sample.workload = {workload};
        auto& gpu = sample.sceneGraph;
        sample.attempt = gpu.attempt = p::Attempt::Submitted;
        gpu.state = State::Available;
        gpu.requested = gpu.actual = p::TimingDetail::All;
        gpu.page = gpu.generation = gpu.domain = 1;
        gpu.stage = p::TimestampStage::AllCommands;
        gpu.validBits = 8;
        gpu.nanosecondsPerTick = 2;
        gpu.upperBoundNs = 400;
        gpu.graph = {100, 190, 180};
        gpu.count = 1;
        gpu.passes[0] = {{'P'}, 0, 0, 1, {107, 118, 22}};
        return sample;
    }

    void CheckIndependentPanel()
    {
        p::History records(7, 1, Budget(2));
        ProfileInspection reader(records, {});
        const auto first = records.Append(IndependentFrame(1, 'A')).value();
        const auto original = reader.Selected().scene.key;
        ProfilerPanel panel;
        auto& io = ImGui::GetIO();
        const auto draw = [&](const ProfileInspection& source)
        {
            ImGui::NewFrame();
            const auto action = panel.Draw(&source, {}, true);
            ImGui::Render();
            return action;
        };
        const auto click = [&](float x, float y)
        {
            io.AddMousePosEvent(x, y);
            draw(reader);
            io.AddMouseButtonEvent(0, true);
            const auto down = draw(reader);
            io.AddMouseButtonEvent(0, false);
            draw(reader);
            draw(reader);
            return down;
        };
        // Default ImGui font, 1000 x 780 display, expanded panel at its initial height.
        panel.Show(ProfilerDisplay::Expanded);
        draw(reader);
        click(60, 473); // Focus details
        click(92, 514); // Independent GPU
        const auto hold = click(110, 568);
        Require(hold.kind == Kind::Hold && hold.handle == first &&
                    hold.ApplySelection(reader, true).Accepted() &&
                    panel.SelectedPass(original) == 0 &&
                    !panel.SelectedPass(reader.Selected().output.key),
                "Timed independent pass did not hold its own graph");
        reader.RequestGraph(GraphRole::Independent);
        const auto second = records.Append(IndependentFrame(2, 'B')).value();
        draw(reader);
        Require(reader.Selected().handle == first && panel.SelectedPass(original) == 0 &&
                    !panel.SelectedPass(reader.Preview(second).scene.key),
                "Same-name pass on the new workload moved the selection");
        panel.Show(ProfilerDisplay::Hidden);
        Require(draw(reader).kind == Kind::None && !panel.Contains(110, 568),
                "Hidden panel consumed input");
        panel.Show(ProfilerDisplay::Expanded);
        draw(reader);
        Require(reader.Selected().handle == first && panel.SelectedPass(original) == 0 &&
                    reader.Request().stage == GraphRequest::Stage::Pending &&
                    reader.Request().role == GraphRole::Independent,
                "Reopening the panel changed the held pass or pending graph request");

        panel.Show(ProfilerDisplay::Hidden);
        p::History restarted(8, 1, Budget(2));
        ProfileInspection reopened(restarted, {});
        auto sample = IndependentFrame(1, 'A');
        sample.key.run = 8;
        const auto reused = restarted.Append(sample).value();
        panel.Show(ProfilerDisplay::Expanded);
        Require(draw(reopened).kind == Kind::None && !panel.SelectedPass(original) &&
                    !panel.SelectedPass(reopened.Selected().scene.key) &&
                    !hold.ApplySelection(reopened, true).Accepted() &&
                    reopened.Selected().mode == ProfileMode::Live &&
                    reopened.Selected().handle == reused &&
                    reopened.Request().stage == GraphRequest::Stage::Idle,
                "A new run inherited the old pass, request or stale click");
    }

    void CheckInput()
    {
        p::History records(7, 1, Budget(16));
        ProfileInspection reader(records, {});
        for (size_t i = 1; i <= 12; ++i)
        {
            auto sample = Frame(i);
            if (i == 4)
            {
                sample.host->intervalNs = 500'000'000;
                sample.host->eventWait = {1, 400'000'000};
                sample.scopes.front().end = 100;
            }
            Require(records.Append(sample).has_value(), "Append failed");
        }
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1000, 780};
        io.DeltaTime = 1.0f / 60;
        io.Fonts->Build();
        ProfilerPanel panel;
        const auto frame = [&]()
        {
            ImGui::NewFrame();
            auto action = panel.Draw(&reader);
            ImGui::Render();
            return action;
        };
        frame();
        Require(!panel.Contains(900, 50), "Hidden overlay captured the camera");
        const auto expandedHeight = panel.ExpandedHeight();
        Require(expandedHeight == 351 && !panel.BottomHeight(), "Incorrect hidden layout estimate");
        panel.Show(ProfilerDisplay::Compact);
        frame();
        Require(panel.Contains(900, 50) && !panel.Contains(500, 700) && !panel.BottomHeight(),
                "Invalid compact bounds");
        io.AddMousePosEvent(745, 110);
        frame();
        io.AddMouseButtonEvent(1, true);
        const auto peak = frame();
        Require(peak.kind == Kind::Hold && peak.handle == records.At(3) &&
                    panel.Display() == ProfilerDisplay::Expanded,
                "Right-click missed the earlier high point");
        io.AddMouseButtonEvent(1, false);
        frame();
        panel.Show(ProfilerDisplay::Compact);
        frame();
        frame();
        io.AddMouseButtonEvent(0, true);
        const auto pressed = frame();
        Require(pressed.preview && pressed.kind == Kind::None, "Expected a compact row preview");
        Require(records.Append(Frame(13)).has_value(), "Append during click failed");
        io.AddMouseButtonEvent(0, false);
        const auto row = frame();
        Require(row.kind == Kind::Hold && row.handle == pressed.preview &&
                    panel.Display() == ProfilerDisplay::Expanded,
                "Click followed a later publication");
        frame();
        Require(panel.Contains(500, 700) && !panel.Contains(900, 50) &&
                    panel.BottomHeight() == expandedHeight,
                "Invalid expanded bounds");
        io.AddMousePosEvent(350, 570);
        const auto hover = frame().preview;
        Require(hover && reader.Selected().mode == ProfileMode::Live,
                "Preview moved live selection");
        io.AddMouseButtonEvent(0, true);
        Require(frame().kind == Kind::None, "Press selected before release");
        io.AddMousePosEvent(685, 570);
        const auto drag = frame();
        Require(drag.preview && drag.preview != hover && drag.kind == Kind::None,
                "Scrub committed or did not move");
        io.AddMouseButtonEvent(0, false);
        const auto click = frame();
        Require(click.kind == Kind::Hold && click.handle == drag.preview &&
                    click.ApplySelection(reader, true).Accepted(),
                "Release did not hold preview");
        io.AddKeyEvent(ImGuiKey_LeftArrow, true);
        const auto key = frame();
        Require(key.kind == Kind::Hold &&
                    key.handle.key.operation + 5 == click.handle.key.operation,
                "Keyboard moved by key arithmetic");
        io.AddKeyEvent(ImGuiKey_LeftArrow, false);
        io.AddMouseWheelEvent(0, 3);
        frame();
        io.AddMousePosEvent(935, 570);
        const auto zoom = frame();
        Require(zoom.preview && zoom.preview->key.operation < records.At(12).key.operation,
                "Wheel did not zoom history");
        io.AddMouseButtonEvent(0, true);
        frame();
        panel.CancelInput();
        io.AddMouseButtonEvent(0, false);
        Require(frame().kind == Kind::None, "Capture loss committed a scrub");
        io.AddMousePosEvent(620, 432);
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMousePosEvent(620, 355);
        frame();
        const auto resized = panel.BottomHeight();
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        frame();
        Require(resized >= 424 && resized <= 426 && panel.BottomHeight() == resized,
                "Leaving the window during resize jumped to the limit");
        io.AddMouseButtonEvent(0, false);
        frame();
        panel.Show(ProfilerDisplay::Hidden);
        Require(frame().kind == Kind::None && !panel.Contains(935, 570) &&
                    reader.Selected().handle == click.handle,
                "Hidden changed selection");
        CheckIndependentPanel();
        CheckMeasurement();
        ImGui::DestroyContext();
    }
}

int main()
try
{
    CheckTimeOrigin();
    CheckDelivery();
    CheckSelection();
    for (size_t capacity : {256, 1024, 4096})
    {
        CheckBuckets(capacity);
    }
    CheckInput();
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
