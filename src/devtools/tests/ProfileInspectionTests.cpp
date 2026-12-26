#include <origo/devtools/ProfileInspection.h>

#include <origo/core/Require.h>
#include <origo/rhi/test/TestDevice.h>

#include <chrono>
#include <iostream>
#include <thread>
#include <utility>

namespace
{
    using namespace origo;
    using namespace origo::devtools;
    using core::Require;
    namespace p = profiling;
    namespace rg = rendergraph;
    constexpr size_t kBytes = 4 * 1024 * 1024;
    constexpr p::HistoryBudget kBudget{2, 4, 1, 4, kBytes, kBytes, 256};

    p::Sample Frame(uint64_t operation, uint64_t run = 7)
    {
        p::Sample sample;
        sample.key = {run, 1, operation};
        sample.scene = 3;
        sample.sequence = operation;
        sample.revision = 4;
        sample.attempt = p::Attempt::Submitted;
        sample.sceneGraph.id = {10, 11, operation, 1, 1};
        sample.sceneGraph.state = p::Availability::Available;
        sample.sceneGraph.graph = {2, 17, 15};
        return sample;
    }

    void CheckLateIndependentTiming()
    {
        p::History history(7, 1, kBudget);
        ProfileInspection inspector(history, {0, 0});
        p::Sample a{};
        a.key = {7, 1, 1};
        a.draws = 1;
        a.attempt = p::Attempt::Submitted;
        a.sceneGraph.id = {1, 2, 1, 1, 1};
        a.sceneGraph.state = p::Availability::Pending;
        a.outputGraph.id = {3, 4, 2, 1, 1};
        a.outputGraph.state = p::Availability::Pending;
        a.presentation = p::Presentation::Offscreen;
        const auto first = history.Append(a).value();
        p::Sample b{};
        b.key = {7, 1, 2};
        b.attempt = p::Attempt::Submitted;
        b.sceneGraph.id = {5, 6, 3, 1, 1};
        b.sceneGraph.state = p::Availability::Available;
        b.acquireSkip = p::AcquireSkip::Timeout;
        const auto second = history.Append(b).value();
        Require(inspector.Hold(second).Accepted(), "Could not hold the clear operation");
        auto primary = a.sceneGraph;
        auto output = a.outputGraph;
        primary.state = output.state = p::Availability::Available;
        Require(!history.DeliverGpu(second, false, primary) &&
                    !history.DeliverGpu(first, true, primary) &&
                    history.DeliverGpu(first, true, output) &&
                    history.DeliverGpu(first, false, primary) &&
                    !history.DeliverGpu(first, false, primary),
                "Independent timing accepted the wrong operation or role");
        const auto selected = inspector.Selected();
        const auto old = inspector.Preview(first);
        Require(selected.mode == ProfileMode::Hold && selected.handle == second &&
                    selected.sample && !selected.sample->draws &&
                    selected.output.state == GraphRetention::NoSubmission &&
                    old.scene.key.role == GraphRole::Independent &&
                    old.output.key.role == GraphRole::Output && old.sample &&
                    old.sample->draws == 1 && !old.sample->Pending(),
                "Late independent timing displaced the held operation");
    }

    void CheckSelection()
    {
        const std::array<p::Entry, 1> dictionary{};
        p::History history(7, 1, kBudget, dictionary);
        ProfileInspection host(history, {0, 0});
        const auto& reader = std::as_const(host);
        const auto start = history.Head();
        Require(!reader.Selected().sample && !host.Freeze().Accepted(), "Invented an operation");
        const auto a = history.Append(Frame(1)).value();
        auto second = Frame(2);
        second.work.state = p::Availability::Pending;
        const auto b = history.Append(second).value();
        Require(reader.Selected().handle == b && reader.Preview(a).handle == a &&
                    reader.Selected().mode == ProfileMode::Live && host.Hold(b).Accepted() &&
                    host.Freeze().Accepted(),
                "Preview changed the selection");
        const auto frozen = reader.Snapshot();
        auto stale = b;
        ++stale.key.dictionary;
        Require(!host.Hold(stale).Accepted() && reader.Selected().mode == ProfileMode::Freeze &&
                    !history.DeliverWork(stale, second.sceneGraph.id, {p::Availability::Available}),
                "A stale generation displaced the frozen selection");
        for (uint64_t i = 3; i < 9; ++i)
        {
            Require(history.Append(Frame(i)).has_value(), "Could not roll history");
        }
        std::array<p::Change, 2> changes{};
        const auto recovery = reader.Read(start, changes);
        Require(recovery.page.gap && !recovery.page.written && recovery.page.earliest > 1 &&
                    recovery.rebuild.data &&
                    recovery.page.cutoff == recovery.rebuild.data->cutoff &&
                    recovery.page.next == history.Head() &&
                    recovery.rebuild.data->members.front().sequence == 7 &&
                    recovery.rebuild.data->members.back().sequence == 8 &&
                    !reader.Preview(a).sample && reader.Selected().sample->Pending(),
                "A cursor gap did not rebuild at its own cutoff");
        const p::WorkRecord work{p::Availability::Available, 8, 25, 25, 25};
        Require(history.DeliverWork(b, second.sceneGraph.id, work) &&
                    !history.DeliverWork(b, second.sceneGraph.id, work) &&
                    reader.Selected().sample->Pending() && host.ResumeHold().Accepted() &&
                    reader.Selected().mode == ProfileMode::Hold &&
                    reader.Selected().sample->work.requested == 25,
                "Delayed work crossed the snapshot cutoff");
        const auto delta = reader.Read(recovery.page.next, changes);
        Require(delta.page.written == 1 && changes[0].handle == b &&
                    changes[0].kind == p::ChangeKind::Work &&
                    frozen.View().definitions.size() == 1 && frozen.View().sample->Pending() &&
                    frozen.View().cutoff == p::Cursor{7, 1, 2},
                "An independent reader advanced the wrong cursor");
        Require(host.Freeze().Accepted(), "Could not freeze updated Hold");
        host.ReleaseHold();
        Require(!history.Find(b) && host.ResumeHold().refusal == p::Refusal::Invalid &&
                    reader.Selected().mode == ProfileMode::Freeze &&
                    reader.Selected().sample->work.requested == 25,
                "Expired Hold discarded its frozen copy");
        host.Live();
        Require(reader.Selected().sample->sequence == 8 && history.PinsAvailable() == 1,
                "Live did not follow the last publication");

        p::History next(8, 1, kBudget);
        ProfileInspection reentered(next, {0, 0});
        const auto reused = next.Append(Frame(1, 8)).value();
        Require(reused.slot == a.slot && !reentered.Hold(a).Accepted() &&
                    !reentered.Preview(a).sample && reentered.Read(start, changes).page.stale &&
                    reentered.Selected().handle == reused,
                "Re-entering the host accepted an old key");
    }

    void CheckRefusals()
    {
        auto budget = kBudget;
        budget.snapshotBytes = sizeof(p::Snapshot) + sizeof(p::Sample);
        p::History history(7, 1, budget);
        const auto a = history.Append(Frame(1)).value();
        const auto b = history.Append(Frame(2)).value();
        ProfileInspection host(history, {0, 0});
        Require(history.Hold(a), "Missing external reservation");
        const auto busy = host.Hold(b);
        Require(busy.refusal == p::Refusal::Busy && busy.required == 1 && !busy.available &&
                    host.Selected().mode == ProfileMode::Live,
                "Pin exhaustion changed selection");
        history.Release(a);
        Require(host.Hold(a).Accepted() && host.Hold(b).Accepted() && host.Freeze().Accepted(),
                "One pin could not follow a selection change");
        auto external = host.Snapshot();
        Require(host.ResumeHold().Accepted(), "Lost original Hold");
        const auto result = host.Freeze();
        Require(result.refusal == p::Refusal::Busy && result.required == budget.snapshotBytes &&
                    !result.available && host.Selected().mode == ProfileMode::Hold &&
                    host.Selected().handle == b,
                "A refused freeze displaced Hold");
        external = {};
        const auto restored = host.Freeze();
        Require(restored.Accepted() && restored.required == budget.snapshotBytes &&
                    restored.available == budget.snapshotBytes && !history.SnapshotBytesAvailable(),
                "Freeze did not report the original charge after releasing the last reader");
        const auto cursor = history.Head();
        for (uint64_t i = 3; i <= 6; ++i)
        {
            Require(history.Append(Frame(i)).has_value(), "Roll history with a frozen reader");
        }
        std::array<p::Change, 1> changes{};
        const auto failed = host.Read(cursor, changes);
        Require(failed.page.gap && failed.page.next == cursor && !failed.rebuild.data &&
                    failed.rebuild.refusal == p::Refusal::TooLarge && host.Selected().handle == b,
                "A refused rebuild silently skipped missing changes");
    }

    struct Evidence
    {
        rg::GraphSnapshot plan;
        rg::GraphRunRecord run;
    };

    GraphSource MakeGraph(rhi::test::TestDevice& device)
    {
        auto& queue = device.GetDevice().GetGraphicsQueue();
        auto data = std::make_shared<Evidence>();
        data->run.point =
            std::get<rhi::SyncPoint>(queue.Submit(std::get<rhi::CommandList>(queue.Begin())));
        device.Complete(*data->run.point);
        data->run.commands.resize(1);
        data->run.commands.front().accesses.reserve(64);
        data->plan.passes.resize(1);
        data->plan.passes.front().name = "Same pass";
        return {{data, &data->plan}, {data, &data->run}, sizeof(Evidence)};
    }

    void CheckGraphRequests()
    {
        using Stage = GraphRequest::Stage;
        using Retention = GraphRetention;
        rhi::test::TestDevice device;
        const auto graph = MakeGraph(device);
        auto budget = kBudget;
        budget.pins = 2;
        p::History history(7, 1, budget);
        ProfileInspection host(history, {1, kBytes});
        const auto first = history.Append(Frame(1)).value();
        Require(host.Hold(first).Accepted() && host.Freeze().Accepted(), "Select original");
        const auto original = host.Selected().scene.key;
        for (size_t i = 0; i < 10; ++i)
        {
            Require(host.Selected().scene.state == Retention::NotRequested && !host.BeginGraph(),
                    "Missing graph scheduled implicit recording");
        }
        host.RequestGraph(GraphRole::Scene);
        host.CancelGraph();
        Require(!host.BeginGraph() && host.Selected().scene.key == original,
                "Cancelled request was reused");
        host.RequestGraph(GraphRole::Output);
        Require(host.BeginGraph() == GraphRole::Output && !host.BeginGraph(), "Issued twice");
        auto skipped = Frame(2);
        skipped.acquireSkip = p::AcquireSkip::NotReady;
        host.FinishGraph(history.Append(skipped).value());
        Require(host.Request().stage == Stage::Pending && host.BeginGraph() == GraphRole::Output,
                "Acquire skip consumed output request");
        auto frame = Frame(3);
        frame.outputGraph.id = {10, 11, graph.recorded->point->GetValue(), 1, 1};
        const auto next = history.Append(frame).value();
        const auto key = host.Preview(next).output.key;
        Require(host.Publish(next, key, graph) == Retention::Retained, "Output retention");
        host.FinishGraph(next);
        Require(host.Request().stage == Stage::Finished && host.Request().key == key &&
                    host.Request().result == Retention::Retained && !host.BeginGraph() &&
                    host.Selected().scene.key == original &&
                    host.Selected().mode == ProfileMode::Freeze,
                "Explicit retention displaced the old view");
        for (uint64_t i = 4; i <= 7; ++i)
        {
            Require(history.Append(Frame(i)).has_value(), "Roll while jump pending");
        }
        Require(host.Hold(host.Request().handle).Accepted() && host.Selected().output.key == key &&
                    host.Selected().output.recorded == graph.recorded.get(),
                "Jump followed a recycled slot");
        host.RequestGraph(GraphRole::Scene);
        Require(!host.BeginGraph() && host.Request().result == Retention::Busy &&
                    host.Selected().output.key == key,
                "Pinned budget changed selection");
        ProfileInspection tiny(history, {1, 1});
        tiny.RequestGraph(GraphRole::Scene);
        Require(!tiny.BeginGraph() && tiny.Request().result == Retention::TooLarge,
                "Byte refusal at preflight");
        host.Live();
        host.RequestGraph(GraphRole::Scene);
        Require(host.BeginGraph() == GraphRole::Scene, "Slot not released");
        host.FinishGraph({});
        Require(host.Request().result == Retention::Failed && !host.BeginGraph(),
                "Failed recording was silently retried");
    }

    void CheckIndependentRelease()
    {
        rhi::test::TestDevice device;
        const auto first = MakeGraph(device);
        const auto competing = MakeGraph(device);
        const auto next = MakeGraph(device);
        auto budget = kBudget;
        budget.history = 1;
        budget.pins = 2;
        p::History history(7, 1, budget);
        ProfileInspection host(history, {1, kBytes});
        host.RequestGraph(GraphRole::Independent);
        Require(host.BeginGraph() == GraphRole::Independent, "Independent request not admitted");
        p::Sample sample;
        sample.key = {7, 1, 1};
        sample.workload = {'A'};
        sample.attempt = sample.sceneGraph.attempt = p::Attempt::Submitted;
        sample.sceneGraph.id = {1, 1, first.recorded->point->GetValue(), 1, 1};
        const auto original = history.Append(sample).value();
        const auto key = host.Preview(original).scene.key;
        Require(host.Publish(original, key, first) == GraphRetention::Retained,
                "Independent graph not retained");
        host.FinishGraph(original);
        Require(host.Request().result == GraphRetention::Retained && host.Request().key == key &&
                    host.Hold(original).Accepted(),
                "Could not inspect the requested independent graph");

        sample.workload = {'B'};
        sample.key.operation = 2;
        sample.sceneGraph.id = {2, 2, competing.recorded->point->GetValue(), 1, 1};
        const auto latest = history.Append(sample).value();
        host.Live();
        const auto live = host.Selected();
        Require(live.mode == ProfileMode::Live && live.handle == latest &&
                    host.Publish(latest, live.scene.key, competing) == GraphRetention::Busy &&
                    host.Request().stage == GraphRequest::Stage::Finished &&
                    host.Preview(original).scene.plan == first.plan.get() &&
                    host.Preview(original).sample->Workload() == "A" &&
                    history.PinsAvailable() == 1,
                "Live released the explicit request or kept the investigation pin");
        host.CancelGraph();
        Require(!host.Preview(original).sample &&
                    host.Hold(original).refusal == p::Refusal::Invalid &&
                    host.Selected().handle == live.handle && history.PinsAvailable() == budget.pins,
                "Released graph remained selectable after history eviction");
        sample.key.operation = 3;
        sample.sceneGraph.id = {3, 3, next.recorded->point->GetValue(), 1, 1};
        const auto replacement = history.Append(sample).value();
        Require(host.Publish(replacement, key, first) == GraphRetention::Invalid &&
                    host.Publish(replacement, host.Selected().scene.key, next) ==
                        GraphRetention::Retained &&
                    host.Selected().scene.recorded == next.recorded.get(),
                "Stale independent key displaced the new execution or leaked its graph slot");
    }

    void CheckByteEviction()
    {
        rhi::test::TestDevice device;
        const auto graph = MakeGraph(device);
        auto budget = kBudget;
        budget.history = 4;
        p::History history(7, 1, budget);
        const auto add = [&](uint64_t operation)
        {
            auto row = Frame(operation);
            row.sceneGraph.id.point = graph.recorded->point->GetValue();
            row.outputGraph.id = {12, 13, row.sceneGraph.id.point, 1, 1};
            return history.Append(row).value();
        };
        const auto first = add(1);
        ProfileInspection measure(history, {1, kBytes});
        Require(measure.Publish(first, measure.Preview(first).scene.key, graph) ==
                    GraphRetention::Retained,
                "Measure graph size");
        const auto bytes = measure.Preview(first).scene.requiredBytes;
        // Preserve the common owner and original backing capacity. Only the nested
        // command evidence should change the required budget.
        auto data = std::make_shared<Evidence>(*graph.plan, *graph.recorded);
        auto& run = data->run;
        run.commands.front().accesses.reserve(graph.recorded->commands.front().accesses.capacity());
        run.inputStatus = rg::ShaderInputStatus::Available;
        run.shaderInputs.push_back({0, 1, 1, {{"capacity", 25u}}});
        auto& fields = run.shaderInputs.front().fields;
        fields.front().name.reserve(2 * sizeof(std::string));
        const auto extra = run.shaderInputs.capacity() * sizeof(rg::RecordedShaderInputs) +
                           fields.capacity() * sizeof(rg::RecordedPushField) +
                           fields.front().name.capacity() + 1;
        const GraphSource annotated{{data, &data->plan}, {data, &data->run}, sizeof(Evidence)};
        ProfileInspection shortByOne(history, {1, bytes + extra - 1});
        Require(shortByOne.Publish(first, shortByOne.Preview(first).scene.key, annotated) ==
                        GraphRetention::TooLarge &&
                    shortByOne.Preview(first).scene.requiredBytes == bytes + extra,
                "Shader input storage escaped the graph budget");
        ProfileInspection host(history, {3, 3 * bytes});
        const auto second = add(2);
        const auto third = add(3);
        const auto last = add(4);
        for (auto handle : {first, second, third, last})
        {
            Require(host.Publish(handle, host.Preview(handle).scene.key, graph) ==
                        GraphRetention::Retained,
                    "Fill and turn over graph slots");
        }
        auto larger = graph;
        ++larger.ownerBytes;
        Require(host.Publish(last, host.Preview(last).output.key, larger) ==
                        GraphRetention::Retained &&
                    host.Preview(last).scene.plan && host.Preview(last).output.plan &&
                    host.Preview(third).scene.state == GraphRetention::Evicted,
                "Byte pressure displaced the newer graph of the same operation");
    }

    FrozenProfile CheckGraphs()
    {
        rhi::test::TestDevice device;
        const auto first = MakeGraph(device);
        const auto second = MakeGraph(device);
        const auto third = MakeGraph(device);
        p::History history(7, 1, kBudget);
        ProfileInspection host(history, {1, kBytes});
        const auto add = [&](uint64_t operation, const GraphSource& graph)
        {
            auto frame = Frame(operation);
            frame.sceneGraph.id.point = graph.recorded->point->GetValue();
            return history.Append(frame).value();
        };
        const auto a = add(1, first);
        auto key = host.Preview(a).scene.key;
        auto wrong = key;
        ++wrong.submission.queue;
        auto foreign = key;
        ++foreign.origin.dictionary;
        auto output = key;
        output.role = GraphRole::Output;
        Require(host.Publish(a, wrong, first) == GraphRetention::Invalid &&
                    host.Publish(a, foreign, first) == GraphRetention::Invalid &&
                    host.Publish(a, output, first) == GraphRetention::Invalid &&
                    host.Publish(a, key, second) == GraphRetention::Invalid &&
                    host.Publish(a, key, first) == GraphRetention::Retained &&
                    host.Publish(a, key, first) == GraphRetention::Invalid &&
                    host.Hold(a).Accepted() && host.Freeze().Accepted(),
                "Wrong or duplicate execution accepted");
        const auto bytes = host.Selected().scene.requiredBytes;
        Require(bytes >= sizeof(Evidence) + 64 * sizeof(size_t), "Nested payload not charged");
        auto copy = host.Snapshot();
        host.Live();
        const auto b = add(2, second);
        Require(host.Publish(b, host.Preview(b).scene.key, second) == GraphRetention::Busy &&
                    !host.Preview(b).scene.plan && !host.Preview(b).scene.available.graphs &&
                    host.Preview(b).sample->sceneGraph.graph.nanoseconds == 15 &&
                    copy.View().scene.plan == first.plan.get(),
                "Graph exhaustion lost timing or displaced a frozen graph");
        std::jthread reader(
            [snapshot = std::move(copy)]() mutable
            {
                auto another = snapshot;
                snapshot = {};
                Require(another.View().scene.plan->passes.front().name == "Same pass",
                        "Reader lost its immutable graph");
                another = {};
            });
        // Observe release through the production admission check. The join
        // deliberately comes after the new graph has reused the slot.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        host.RequestGraph(GraphRole::Scene);
        while (!host.BeginGraph())
        {
            Require(host.Request().result == GraphRetention::Busy &&
                        std::chrono::steady_clock::now() < deadline,
                    "Last reader did not release the graph budget");
            std::this_thread::yield();
            host.RequestGraph(GraphRole::Scene);
        }
        host.CancelGraph();
        const auto c = add(3, third);
        Require(host.Publish(c, host.Preview(c).scene.key, third) == GraphRetention::Retained &&
                    host.Selected().scene.recorded == third.recorded.get(),
                "Graph slot was not reusable after closing the last reader");

        ProfileInspection small(history, {2, bytes - 1});
        Require(small.Preview(c).scene.state == GraphRetention::NotRequested &&
                    small.Publish(c, small.Preview(c).scene.key, {}) == GraphRetention::Failed &&
                    small.Selected().scene.state == GraphRetention::Failed &&
                    small.Selected().sample->sceneGraph.state == p::Availability::Available,
                "Failed graph capture erased timing or appeared unrequested");
        Require(small.Publish(b, small.Preview(b).scene.key, second) == GraphRetention::TooLarge &&
                    small.Preview(b).scene.requiredBytes == bytes,
                "One-byte short graph budget admitted a record");
        ProfileInspection exact(history, {2, bytes});
        Require(exact.Publish(b, exact.Preview(b).scene.key, second) == GraphRetention::Retained &&
                    exact.Publish(c, exact.Preview(c).scene.key, third) ==
                        GraphRetention::Retained &&
                    exact.Preview(b).scene.state == GraphRetention::Evicted &&
                    exact.Preview(c).output.state == GraphRetention::NoSubmission &&
                    exact.Freeze().Accepted(),
                "Byte eviction changed the wrong graph");
        auto independent = Frame(4);
        independent.scene = 0;
        independent.sceneGraph.id.point = first.recorded->point->GetValue();
        const auto standalone = history.Append(independent).value();
        const auto primary = host.Preview(standalone).scene.key;
        Require(primary.role == GraphRole::Independent &&
                    host.Publish(standalone, primary, first) == GraphRetention::Retained &&
                    !host.Preview(a).sample && host.Selected().handle == standalone,
                "An independent graph inherited the old slot's identity");
        return exact.Snapshot();
    }
}

int main()
try
{
    CheckSelection();
    CheckLateIndependentTiming();
    CheckRefusals();
    CheckGraphRequests();
    CheckIndependentRelease();
    CheckByteEviction();
    const auto frozen = CheckGraphs();
    origo::core::Require(frozen.View().scene.plan->passes.front().name == "Same pass" &&
                             frozen.View().sample->sequence == 3,
                         "Reader lost graph after host destruction");
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
