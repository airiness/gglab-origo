#include <origo/profiling/MeasurementSummary.h>

#include "AllocationProbe.h"
#include <origo/core/Require.h>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace
{
    using namespace origo::profiling;
    using origo::core::Require;

    constexpr uint64_t kRun = (uint64_t{1} << 54) + 7;
    constexpr uint64_t kGeneration = 3;
    constexpr size_t kBytes = 16 * 1024 * 1024;
    constexpr HistoryBudget kBudget{3, 4, 2, 5, kBytes, kBytes, 128};

    Sample Frame(uint64_t index)
    {
        Sample sample;
        sample.key = {kRun, kGeneration, index};
        sample.attempt = Attempt::Submitted;
        sample.sequence = index;
        sample.revision = 1;
        sample.scene = 4;
        sample.sceneGraph.id = {index * 2, index * 2 + 1, kRun + index, 1, 1};
        sample.sceneGraph.state = Availability::Available;
        sample.sceneGraph.graph = {10, 20, 10};
        sample.work = {Availability::Available, index, 1, 1, 1, 1};
        return sample;
    }

    Sample Independent(uint64_t index, std::string_view label)
    {
        auto sample = Frame(index);
        sample.scene = sample.sequence = sample.revision = 0;
        sample.work = {};
        sample.color = index;
        sample.sceneGraph.attempt = Attempt::Submitted;
        std::ranges::copy(label, sample.workload.begin());
        return sample;
    }

    void CheckAdmissionAndDelivery()
    {
        History history(kRun, kGeneration, kBudget);
        const auto start = history.Head();
        for (int channel = 0; channel < 4; ++channel)
        {
            auto row = Frame(1);
            row.sceneGraph.id.point = 0;
            switch (channel)
            {
            case 0:
                row.sceneGraph.state = Availability::Pending;
                break;
            case 1:
                row.outputGraph.state = Availability::Pending;
                break;
            case 2:
                row.work.state = Availability::Pending;
                break;
            case 3:
                row.presentation = Presentation::Pending;
                break;
            }
            Require(!history.Append(row), "Accepted a pending channel with no completion point");
        }
        auto row = Frame(1);
        ++row.key.run;
        Require(!history.Append(row), "Accepted a foreign run");
        row = Frame(1);
        ++row.key.dictionary;
        Require(!history.Append(row), "Accepted a foreign dictionary");
        Require(history.Rejected() == 6 && history.Head() == start && !history.Size() &&
                    !history.Missing() && !history.Pending(),
                "Invalid input changed coverage");

        row = Frame(1);
        auto& gpu = row.sceneGraph;
        gpu.state = Availability::Pending;
        gpu.count = 1;
        gpu.requested = gpu.actual = TimingDetail::Selected;
        gpu.attempt = Attempt::Submitted;
        gpu.barriers = {1, 2, 3};
        gpu.target[0] = 'A';
        const auto handle = history.Append(row).value();
        const auto published = history.Head();
        Require(!history.Append(row) && !history.Missing() && history.Head() == published,
                "Duplicate operation created an artificial gap");
        auto result = gpu;
        result.state = Availability::Available;
        const auto reject = [&](auto change)
        {
            auto invalid = result;
            change(invalid);
            Require(!history.DeliverGpu(handle, false, invalid) && history.Head() == published &&
                        history.Pending() == 1 &&
                        history.Find(handle)->sceneGraph.barriers == gpu.barriers,
                    "Illegal delivery mutated or settled its admission");
        };
        reject([](auto& g) { g.requested = TimingDetail::All; });
        reject([](auto& g) { g.actual = TimingDetail::Off; });
        reject([](auto& g) { ++g.issue; });
        reject([](auto& g) { g.attempt = Attempt::Cancelled; });
        reject([](auto& g) { g.target[0] = 'B'; });
        reject([](auto& g) { g.targetOccurrence = 2; });
        reject([](auto& g) { g.barriers.reset(); });
        for (double value : {-1., std::numeric_limits<double>::infinity(),
                             std::numeric_limits<double>::quiet_NaN()})
        {
            reject([&](auto& g) { g.graph.nanoseconds = value; });
            reject([&](auto& g) { g.passes[0].body.nanoseconds = value; });
        }
        Require(history.DeliverGpu(handle, false, result) && !history.Pending(),
                "Corrected delivery did not settle");
        auto invalid = handle;
        ++invalid.key.run;
        const auto available = history.SnapshotBytesAvailable();
        test::StartProbe();
        const auto refused = history.Freeze(std::span{&invalid, 1});
        const auto allocations = test::StopProbe();
        Require(refused.refusal == Refusal::Invalid && !allocations &&
                    available == history.SnapshotBytesAvailable(),
                "Invalid freeze allocated storage");
    }

    void CheckCpuCopy()
    {
        auto sample = Frame(1);
        std::array<ScopeRecord, kMaxScopes + 1> scopes{};
        std::array<CounterRecord, kMaxCounters + 1> counters{};
        scopes[0] = {2, kNoScope, 9, 12};
        OperationBlock block{sample.key, {}};
        block.records.operation = sample.key.operation;
        block.records.sampling = {true, true};
        block.records.ticksPerSecond = 1000;
        block.records.scopes = std::span(scopes).first(1);
        block.records.counters = std::span(counters).first(1);
        Require(sample.CopyCpu(block) && sample.scopeCount == 1 && sample.counterCount == 1 &&
                    sample.scopes[0].begin == 9 && sample.ticksPerSecond == 1000 &&
                    sample.sampling.counters,
                "Missing CPU recording fields");
        ++block.key.operation;
        Require(!sample.CopyCpu(block), "Copied another operation");
        block.key = sample.key;
        block.records.scopes = scopes;
        Require(!sample.CopyCpu(block), "Oversized CPU scope block");
        block.records.scopes = {};
        block.records.counters = counters;
        Require(!sample.CopyCpu(block) && sample.scopeCount == 1,
                "Oversized block replaced CPU data");
        block.records.counters = {};
        block.records.diagnostics.droppedScopes = 1;
        Require(!sample.CopyCpu(block) && sample.diagnostics.droppedScopes == 1,
                "Invalid CPU recording lost its diagnostic");
    }

    void CheckStrictDeadline()
    {
        for (uint64_t now : {9u, 10u, 11u})
        {
            History history(kRun, kGeneration, kBudget);
            MeasurementWindow window(history, {1, 0, 1, 10});
            auto sample = Frame(1);
            sample.work.state = Availability::Pending;
            const auto handle = history.Append(sample).value();
            window.Observe(handle);
            Require(!window.Collect(8) &&
                        history.DeliverWork(handle, sample.sceneGraph.id, Frame(1).work),
                    "Expected a final work delivery before the next collection");
            Require(window.Collect(now) &&
                        window.Reason() ==
                            (now < 10 ? StopReason::Complete : StopReason::Deadline) &&
                        AnalyzeMeasurement(window).Success() == (now < 10),
                    "Deadline must take precedence over a ready set");
        }
    }

    void CheckChanges()
    {
        History history(kRun, kGeneration, kBudget);
        const auto initial = history.Head();
        auto b = Frame(2);
        b.work = {Availability::Pending};
        b.sceneGraph.state = Availability::Pending;
        b.sceneGraph.page = 4;
        b.sceneGraph.generation = 15;
        b.sceneGraph.domain = 6;
        const auto a = history.Append(Frame(1)).value();
        const auto held = history.Append(b).value();
        Require(history.Hold(held), "Hold B");
        std::array<Change, 2> old{};
        const auto page = history.Read(initial, old);
        Require(page.written == 2 && old[1].handle == held && !page.gap, "Initial reader page");
        const auto early = history.Freeze(std::span{&held, 1});
        for (uint64_t i = 3; i <= 10; ++i)
        {
            Require(history.Append(Frame(i)).has_value(), "History exhausted while rolling");
        }
        Require(!history.Find(a) && history.Size() == 3 && history.Find(held) &&
                    history.Pending() == 1,
                "Held member lost its original identity");
        const auto base = history.Head();
        auto timing = b.sceneGraph;
        timing.state = Availability::Available;
        timing.generation++;
        Require(!history.DeliverGpu(held, false, timing), "Reused timestamp page accepted");
        timing.state = Availability::ReadFailed;
        Require(!history.DeliverGpu(held, false, timing), "A stale error settled a newer page");
        timing.state = Availability::Available;
        --timing.generation;
        auto other = held;
        ++other.key.run;
        Require(!history.DeliverGpu(other, false, timing) &&
                    history.DeliverGpu(held, false, timing) &&
                    !history.DeliverGpu(held, false, timing),
                "Foreign or duplicate timestamp accepted");
        auto work = Frame(2).work;
        work.requested = 25;
        Require(!history.DeliverWork(held, Frame(10).sceneGraph.id, work) &&
                    history.DeliverWork(held, b.sceneGraph.id, work) && !history.Pending(),
                "Delayed work was attributed to the latest submission");
        auto late = history.Freeze(std::span{&held, 1});
        history.Release(held);
        Require(!history.Find(held) && early.data->members[0].Pending() &&
                    late.data->members[0].work.requested == 25 &&
                    !late.data->members[0].Pending() &&
                    early.data->cutoff.position < late.data->cutoff.position,
                "Snapshots changed after eviction");
        std::array<Change, 5> changes{};
        const auto delta = history.Read(base, changes);
        Require(delta.written == 2 && changes[1].handle == held &&
                    changes[1].work.requested == 25 && changes[1].origin == b.sceneGraph.id &&
                    old[1].work.state == Availability::Pending,
                "Late publication did not reach the second reader");
        const auto gap = history.Read(page.next, changes);
        const auto rebuilt = history.Rebuild();
        Require(gap.gap && !gap.written &&
                    gap.earliest == gap.cutoff.position - kBudget.changes + 1 &&
                    rebuilt.data->cutoff == gap.cutoff && rebuilt.data->members.size() == 3 &&
                    history.Read({kRun + 1, kGeneration, 0}, changes).stale &&
                    history.Read({kRun, kGeneration + 1, 0}, changes).stale,
                "Expired cursor lacked a recoverable gap");
        const auto next = history.Append(Frame(11)).value();
        const auto incremental = history.Read(rebuilt.data->cutoff, changes);
        Require(incremental.written == 2 && changes[0].kind == ChangeKind::Evicted &&
                    changes[1].handle == next && changes[1].kind == ChangeKind::Published,
                "Cannot resume after rebuilding");
        for (size_t i = 0; i < 3; ++i)
        {
            Require(rebuilt.data->members[i].sequence == i + 8 &&
                        history.Find(history.At(i))->sequence == i + 9,
                    "Rebuild plus incremental change disagrees with execution order");
        }
    }

    void CheckBudgets()
    {
        auto budget = kBudget;
        budget.snapshotBytes = sizeof(Snapshot) + sizeof(Sample);
        History history(kRun, kGeneration, budget);
        const auto a = history.Append(Frame(1)).value();
        const auto b = history.Append(Frame(2)).value();
        const std::array pair{a, b};
        const auto one = std::span{pair}.first(1);
        auto frozen = history.Freeze(one);
        const auto blocked = history.Freeze(one);
        Require(frozen.data && blocked.refusal == Refusal::Busy && blocked.available == 0 &&
                    history.Freeze(pair).refusal == Refusal::TooLarge,
                "Byte and group limits were conflated");
        auto reader = frozen.data;
        frozen.data.reset();
        Require(!history.CanFreeze(1), "Shared snapshot released its budget too early");
        reader.reset();
        test::FailAllocation();
        const auto failed = history.Freeze(one);
        Require(failed.refusal == Refusal::AllocationFailed && history.CanFreeze(1) &&
                    history.Freeze(one).data,
                "Allocation failure lost a prior member or leaked snapshot budget");
        budget.storageBytes = 1;
        try
        {
            History impossible(kRun, kGeneration, budget);
            throw std::runtime_error("Unbounded storage");
        }
        catch (const std::length_error&)
        {
        }
        budget = kBudget;
        budget.historyRecords = Frame(1).Records();
        History limited(kRun, kGeneration, budget);
        Require(limited.Append(Frame(1)) && limited.Append(Frame(2)) && limited.Size() == 1,
                "Record budget did not evict whole groups");

        auto full = Frame(1);
        full.scopeCount = full.scopes.size();
        full.counterCount = full.counters.size();
        full.sceneGraph.count = full.sceneGraph.passes.size();
        full.outputGraph.count = full.outputGraph.passes.size();
        full.outputGraph.id = {4, 5, kRun + 2, 1, 1};
        full.outputGraph.state = Availability::Pending;
        budget.historyRecords = Sample::kMaxRecords;
        History exact(kRun, kGeneration, budget);
        Require(full.Records() == budget.historyRecords && exact.Append(full),
                "A full operation did not fit the maximum record count");
        --budget.historyRecords;
        History shortByOne(kRun, kGeneration, budget);
        Require(!shortByOne.Append(full) && !shortByOne.Size() && !shortByOne.Pending(),
                "An incomplete operation entered the history");
    }

    void CheckRepeatedRecovery()
    {
        auto budget = kBudget;
        budget.history = budget.pending = budget.pins = 1;
        budget.snapshotBytes = sizeof(Snapshot) + sizeof(Sample);
        History history(kRun, kGeneration, budget);
        const auto slots = history.SlotCount();
        constexpr size_t kCycles = 4096;
        for (size_t cycle = 0; cycle < kCycles; ++cycle)
        {
            auto a = Frame(2 * cycle + 1);
            a.work = {Availability::Pending};
            auto b = Frame(a.sequence + 1);
            b.work = {Availability::Pending};
            const auto held = history.Append(a).value();
            Require(history.Hold(held) && !history.Append(b) && history.Pending() == 1,
                    "Pending capacity did not reject a second delivery");
            {
                const auto handles = std::span{&held, 1};
                const auto frozen = history.Freeze(handles);
                Require(frozen.data && history.Freeze(handles).refusal == Refusal::Busy &&
                            !history.SnapshotBytesAvailable(),
                        "Snapshot capacity did not saturate");
                const auto work = Frame(a.sequence).work;
                test::StartProbe();
                const bool delivered = history.DeliverWork(held, a.sceneGraph.id, work);
                const auto next = history.Append(b);
                const auto allocations = test::StopProbe();
                Require(delivered && next && !allocations && frozen.data->members[0].Pending() &&
                            !history.Find(held)->Pending() && !history.Hold(*next) &&
                            !history.DeliverWork(*next, a.sceneGraph.id, work) &&
                            history.DeliverWork(*next, b.sceneGraph.id, Frame(b.sequence).work),
                        "Backpressure displaced a reader or accepted the previous result");
                history.Release(held);
            }
            Require(history.Size() == 1 && history.SlotCount() == slots && !history.Pending() &&
                        history.PinsAvailable() == 1 && !history.Find(held) &&
                        history.SnapshotBytesAvailable() == budget.snapshotBytes &&
                        history.Missing() == cycle + 1,
                    "Resources did not recover");
        }
        Require(history.Evicted() == kCycles * 2 - 1, "Lost a history generation");
    }

    // Exercise only the CPU reader and writer. Keep fixture creation outside the timed loops.
    void Replay()
    {
        using std::chrono::duration_cast;
        using std::chrono::nanoseconds;
        using std::chrono::steady_clock;
        constexpr size_t kBatch = 300;
        constexpr size_t kIterations = 100;
        std::vector<Sample> samples;
        for (size_t i = 1; i <= kBatch; ++i)
        {
            samples.push_back(Frame(i));
        }
        std::array<Handle, kBatch> handles{};
        std::array<Change, kBatch> changes{};
        std::cout
            << "round,case,iterations,members,totalNs,allocations,bytesPerSnapshot,checksum\n";
        for (size_t round = 1; round <= 7; ++round)
        {
            History history(kRun, kGeneration,
                            {kBatch, 0, 0, kBatch * 2, kBytes, kBytes, kBatch * 4});
            auto publish = [&]
            {
                for (size_t i = 0; i < kBatch; ++i)
                {
                    samples[i].key.operation += kBatch;
                    handles[i] = history.Append(samples[i]).value();
                }
                return handles.back().key.operation;
            };
            const auto measure = [&](std::string_view name, auto step, size_t bytes = 0)
            {
                uint64_t sum = 0;
                test::StartProbe();
                const auto begin = steady_clock::now();
                for (size_t i = 0; i < kIterations; ++i)
                {
                    sum += step();
                }
                const auto elapsed = duration_cast<nanoseconds>(steady_clock::now() - begin);
                const auto allocations = test::StopProbe();
                Require(sum != 0 && (bytes || !allocations), "Incomplete replay or hot allocation");
                std::cout << round << ',' << name << ',' << kIterations << ',' << kBatch << ','
                          << elapsed.count() << ',' << allocations << ',' << bytes << ',' << sum
                          << '\n';
            };
            publish();
            measure("replace", publish);
            const auto cursor = history.Head();
            const auto last = publish();
            measure("read",
                    [&]
                    {
                        const auto first = history.Read(cursor, changes);
                        const auto second = history.Read(first.next, changes);
                        Require(first.written == kBatch && second.written == kBatch &&
                                    second.next == second.cutoff &&
                                    changes.back().handle == handles.back(),
                                "Missing replay delta");
                        return changes.back().handle.key.operation;
                    });
            measure("lookup",
                    [&]
                    {
                        uint64_t sum = 0;
                        for (const auto handle : handles)
                        {
                            sum += history.Find(handle)->sequence;
                        }
                        Require(sum == kBatch * (kBatch + 1) / 2, "Wrong replay selection");
                        return sum;
                    });
            measure(
                "freeze",
                [&]
                {
                    const auto frozen = history.Freeze(handles);
                    Require(frozen.data && frozen.data->members.back().key.operation == last,
                            "Replay snapshot lost its cutoff");
                    return frozen.data->members.back().key.operation;
                },
                history.SnapshotBytes(kBatch).value());
        }
    }

    void CheckIncremental(size_t size)
    {
        auto budget = kBudget;
        budget.history = size;
        budget.historyRecords = size * 4;
        History history(kRun, kGeneration, budget);
        for (size_t i = 1; i <= size; ++i)
        {
            static_cast<void>(history.Append(Frame(i)));
        }
        const auto head = history.Head();
        std::array<Change, 2> changes{};
        test::StartProbe();
        const auto last = history.Append(Frame(size + 1));
        const auto page = history.Read(head, changes);
        const auto allocations = test::StopProbe();
        Require(last && !allocations && page.written == 2 && page.next == page.cutoff &&
                    changes[1].handle == *last,
                "Fixed delta depended on retained history size");
    }

    void CheckWindow()
    {
        auto budget = kBudget;
        constexpr size_t count = 300;
        budget.pins = count;
        History history(kRun, kGeneration, budget);
        const WindowPlan plan{count, 1, count + 2, 100};
        MeasurementWindow window(history, plan);
        auto warm = Frame(1);
        warm.work = {Availability::Pending};
        const auto before = history.Append(warm).value();
        window.Observe(before);
        auto failed = Frame(2);
        failed.sceneGraph = {};
        failed.sequence = 0;
        failed.scopeCount = 1;
        failed.scopes[0] = {0, kNoScope, 1, 14};
        window.Observe(history.Append(failed).value());
        for (size_t i = 0; i < count; ++i)
        {
            auto item = Frame(i + 3);
            if (i == 1 || i == 2)
            {
                item.sceneGraph.state = Availability::Unsupported;
            }
            if (i >= 2 && i < 7)
            {
                item.work.state = Availability::BudgetFull;
            }
            if (i == 8)
            {
                item.work.effective = 0;
            }
            window.Observe(history.Append(item).value());
        }
        window.Observe(history.Append(Frame(303)).value());
        Require(window.Progress().pending == 0 && window.Progress().failed == 2,
                "Progress counted warm-up or optional work gaps as failures");
        Require(history.DeliverWork(before, warm.sceneGraph.id, Frame(1).work) &&
                    window.Collect(90),
                "An excluded warmup blocked collection");
        const auto& snapshot = *window.Report().data;
        const auto stats = Summarize(snapshot, plan);
        Require(window.Failures() == 1 && window.FailedTicks() == 13 && window.Warmed() == 1 &&
                    snapshot.members.front().sequence == 3 &&
                    snapshot.members.back().sequence == 302 && stats.members == 300 &&
                    stats.scene == 298 && stats.work == 295 && stats.joint == 294 &&
                    stats.nonzeroWork == 293 && !stats.complete && stats.missingRequired == 2,
                "A missing observation was replaced or counted as a zero");
        const auto review = AnalyzeMeasurement(window);
        const auto& scene = review.sceneNs;
        Require(!review.Success() && review.sceneStates.at(Availability::Unsupported) == 2 &&
                    review.workStates.at(Availability::BudgetFull) == 5 && scene.count == 298 &&
                    review.effectiveItems.count == 295 &&
                    review.sceneNsPerEffectiveItem.count == 293 && !review.cpuNs.p50 &&
                    !review.outputNs.maximum && scene.p50->value == 10 &&
                    scene.p50->key == snapshot.members[150].key &&
                    scene.p95->key == snapshot.members[285].key &&
                    scene.maximum->key == snapshot.members.back().key &&
                    review.effectiveItems.p50->key == snapshot.members[152].key,
                "Nearest ranks must preserve execution order across ties, holes and zero work");
    }

    void CheckRankLookup()
    {
        MeasurementSummary review;
        {
            auto budget = kBudget;
            budget.pins = 4;
            History history(kRun, kGeneration, budget);
            MeasurementWindow window(history, {4, 0, 4, 10});
            bool refused = false;
            try
            {
                static_cast<void>(AnalyzeMeasurement(window));
            }
            catch (const std::logic_error&)
            {
                refused = true;
            }
            Require(refused, "An active measurement was reviewed before cutoff");
            for (uint64_t i = 1; i <= 4; ++i)
            {
                auto sample = Frame(i);
                sample.sceneGraph.graph.nanoseconds = static_cast<double>(i * 10);
                sample.work.effective = static_cast<uint32_t>(i * i);
                sample.scopeCount = 1;
                sample.ticksPerSecond = 1'000'000'000;
                sample.scopes[0] = {0, kNoScope, kRun, kRun + 4 - i};
                sample.scopes[0].complete = i != 3;
                sample.valid = i != 2;
                window.Observe(history.Append(sample).value());
            }
            Require(window.Collect(1), "Cannot seal rank fixture");
            review = AnalyzeMeasurement(window);
            Require(review.snapshot == window.Report().data, "Review copied the snapshot");
        }
        const auto key = review.sceneNsPerEffectiveItem.maximum->key;
        const auto* member = review.Find(key);
        Require(member && member->sequence == 1 && review.sceneNs.p50->key.operation == 3 &&
                    !review.Success() && review.coverage.excluded == 1 && review.cpuNs.count == 2 &&
                    review.cpuNs.p50->value == 0 && review.cpuNs.maximum->value == 3 &&
                    review.Find(Frame(2).key) &&
                    !review.Find({key.run + 1, key.dictionary, key.operation}) &&
                    !review.Find({key.run, key.dictionary + 1, key.operation}) &&
                    !review.Find({key.run, key.dictionary, 5}),
                "Rank lookup confused a live slot, an excluded member or another run");
    }

    void CheckFailedPresentation()
    {
        for (const bool delayed : {false, true})
        {
            History history(kRun, kGeneration, kBudget);
            MeasurementWindow window(history, {1, 0, 1, 15, Anchor::Output});
            auto item = Frame(1);
            item.outputGraph.id = {4, 5, kRun + 2, 1, 1};
            item.presentation = delayed ? Presentation::Pending : Presentation::Failed;
            const auto handle = history.Append(item).value();
            window.Observe(handle);
            if (delayed)
            {
                Require(!window.Collect(1) &&
                            history.Present(handle, item.outputGraph.id, Presentation::Failed) &&
                            !history.Present(handle, item.outputGraph.id, Presentation::Presented),
                        "presentation must settle exactly once");
            }
            Require(!history.Pending() && window.Collect(2), "failed presentation stayed pending");
            const auto review = AnalyzeMeasurement(window);
            Require(!review.Success() && !review.coverage.businessValid &&
                        review.coverage.excluded == 1 && !review.sceneNs.count &&
                        !review.snapshot->members.front().Eligible(),
                    "failed presentation counted as a successful measurement");
        }
    }

    void CheckCutoff()
    {
        History history(kRun, kGeneration, kBudget);
        MeasurementWindow window(history, {1, 0, 1, 15});
        auto item = Frame(1);
        item.work = {Availability::Pending};
        const auto handle = history.Append(item).value();
        window.Observe(handle);
        Require(window.Progress().pending == 1 && !window.Progress().failed &&
                    !window.Collect(14) && window.Collect(15) &&
                    window.Reason() == StopReason::Deadline && history.Pending() == 1,
                "Deadline retired a pending observation");
        Require(history.DeliverWork(handle, item.sceneGraph.id, Frame(1).work) &&
                    window.Report().data->members[0].Pending() && !history.Find(handle)->Pending(),
                "Late work rewrote a sealed report");
        MeasurementWindow changed(history, {2, 0, 2, 50});
        changed.Observe(history.Append(Frame(2)).value());
        item = Frame(3);
        item.configuration++;
        changed.Observe(history.Append(item).value());
        Require(changed.Reason() == StopReason::ConfigurationChanged && changed.Size() == 1,
                "A policy boundary merged incompatible executions");
        MeasurementWindow stop(history, {1, 0, 1, 10});
        stop.Stop();
        Require(stop.State() == WindowState::Review && !stop.Size() &&
                    stop.Reason() == StopReason::Stopped,
                "Early stop invented a member");
        Require(!AnalyzeMeasurement(stop).Success() && !AnalyzeMeasurement(stop).cpuNs.p95,
                "Empty window reported a percentile or success");
        MeasurementWindow external(history, {2, 0, 2, 50});
        external.Observe(history.Append(Frame(4)).value());
        external.ConfigurationChanged();
        external.Stop();
        Require(external.State() == WindowState::Review && external.Size() == 1 &&
                    external.Reason() == StopReason::ConfigurationChanged &&
                    !external.Progress().pending,
                "A boundary without another submission lost the original stop reason");
    }

    void CheckIndependentChanges()
    {
        auto budget = kBudget;
        budget.pins = 3;
        History history(kRun, kGeneration, budget);
        MeasurementWindow cancelled(history, {1, 0, 1, 10, Anchor::Independent});
        cancelled.ConfigurationChanged();
        const auto red = history.Append(Independent(1, "Clear / Red")).value();
        cancelled.Observe(red);
        Require(cancelled.Reason() == StopReason::ConfigurationChanged && !cancelled.Attempts() &&
                    !cancelled.Size() && !AnalyzeMeasurement(cancelled).Success(),
                "A cancelled start admitted the first operation under new conditions");

        MeasurementWindow warming(history, {1, 1, 2, 10, Anchor::Independent});
        MeasurementWindow recording(history, {2, 0, 2, 10, Anchor::Independent});
        warming.Observe(red);
        recording.Observe(red);
        auto changed = Independent(2, "Quadrants");
        ++changed.configuration;
        const auto next = history.Append(changed).value();
        warming.Observe(next);
        recording.Observe(next);
        Require(warming.Reason() == StopReason::ConfigurationChanged && warming.Warmed() == 1 &&
                    warming.Attempts() == 1 && !warming.Size(),
                "A workload switch reused another workload's warmup");
        const auto review = AnalyzeMeasurement(recording);
        const auto* member = review.Find(red.key);
        Require(review.stop == StopReason::ConfigurationChanged && !review.Success() &&
                    recording.Attempts() == 1 && recording.Size() == 1 && member &&
                    member->Workload() == "Clear / Red" && !review.Find(next.key),
                "A partial measurement lost the original workload or included its replacement");
    }

    void CheckIndependentCutoffs()
    {
        auto budget = kBudget;
        budget.pins = 4;
        History history(kRun, kGeneration, budget);
        MeasurementWindow early(history, {2, 1, 4, 10, Anchor::Independent, true, true});
        MeasurementWindow late(history, {2, 1, 4, 20, Anchor::Independent, true, true});
        const auto publish = [&](const Sample& sample)
        {
            const auto handle = history.Append(sample).value();
            early.Observe(handle);
            late.Observe(handle);
            return handle;
        };
        publish(Frame(1));
        Require(early.State() == WindowState::Warmup && !early.Warmed() && early.Failures() == 1,
                "A scene submission warmed an independent measurement");
        publish(Independent(2, "Clear / Red"));
        auto red = Independent(3, "Clear / Red");
        red.acquireSkip = AcquireSkip::NotReady;
        publish(red);
        auto cyan = Independent(4, "Clear / Cyan");
        cyan.outputGraph = cyan.sceneGraph;
        cyan.outputGraph.id = {10, 11, kRun + 5, 1, 1};
        cyan.producerPoint = cyan.sceneGraph.id.point;
        cyan.producerColor = cyan.color;
        cyan.presentation = Presentation::Presented;
        cyan.outputGraph.state = Availability::Pending;
        cyan.outputGraph.graph = {};
        const auto last = publish(cyan);
        Require(early.State() == WindowState::Collecting && early.Warmed() == 1 &&
                    early.Attempts() == 4 && early.Failures() == 1 && early.Size() == 2 &&
                    early.Progress().pending == 1 && early.Progress().failed == 1,
                "Changing color or skipping output displaced an independent member");
        const auto cutoff = history.Head();
        Require(!early.Collect(9) && early.Collect(10) && !late.Collect(10),
                "Pending output did not respect the two collection deadlines");
        auto output = cyan.outputGraph;
        output.state = Availability::Available;
        output.graph = {20, 27, 7};
        Require(history.DeliverGpu(last, true, output) && late.Collect(11) && early.Collect(11),
                "Output did not settle the open window");
        const auto before = AnalyzeMeasurement(early);
        const auto after = AnalyzeMeasurement(late);
        for (const auto* review : {&before, &after})
        {
            const auto& rows = review->snapshot->members;
            Require(rows.size() == 2 && rows[0].key == red.key && rows[1].key == cyan.key &&
                        rows[0].presentation == Presentation::NoOutput &&
                        !rows[0].outputGraph.id.point && rows[0].Workload() == "Clear / Red" &&
                        rows[1].Workload() == "Clear / Cyan" && review->coverage.scene == 2 &&
                        !review->Success(),
                    "A required but absent output must leave a hole in both independent reports");
        }
        Require(before.stop == StopReason::Deadline && before.snapshot->cutoff == cutoff &&
                    before.coverage.expired == 1 && before.coverage.missingRequired == 2 &&
                    before.snapshot->members[1].outputGraph.state == Availability::Pending &&
                    !before.outputNs.count && after.stop == StopReason::Complete &&
                    after.snapshot->cutoff == history.Head() && after.coverage.expired == 0 &&
                    after.coverage.missingRequired == 1 && after.outputNs.count == 1 &&
                    after.outputNs.maximum->key == cyan.key && after.outputNs.maximum->value == 7,
                "Late output rewrote a sealed report or filled the wrong member");
    }

    void CheckReservations()
    {
        auto budget = kBudget;
        budget.snapshotBytes = sizeof(Snapshot) + budget.pins * sizeof(Sample);
        History history(kRun, kGeneration, budget);
        auto first = Frame(1);
        first.work = {Availability::Pending};
        const auto handle = history.Append(first).value();
        {
            MeasurementWindow window(history, {2, 0, 2, 10});
            window.Observe(handle);
            Require(!history.Hold(handle) && !history.CanFreeze(1) &&
                        history.SnapshotBytes(2) == budget.snapshotBytes &&
                        !history.SnapshotBytes(SIZE_MAX) && history.SnapshotBytesAvailable() == 0 &&
                        history.Freeze(std::span{&handle, 1}).refusal == Refusal::Busy,
                    "A second reader stole an armed window's reservation");
            test::StartProbe();
            const bool sealed = window.Collect(10);
            const auto allocations = test::StopProbe();
            Require(sealed && !allocations && window.Size() == 1 &&
                        history.PinsAvailable() == budget.pins &&
                        window.Report().data->members[0].Pending(),
                    "Deadline needed new storage");
        }
        Require(history.CanFreeze(2), "A released window still holds snapshot storage");
        {
            MeasurementWindow abandoned(history, {2, 0, 2, 10});
            abandoned.Observe(handle);
        }
        Require(history.PinsAvailable() == budget.pins && history.CanFreeze(2),
                "Abandoned window leaked pins");
        for (uint64_t i = 2; i <= 5; ++i)
        {
            Require(history.Append(Frame(i)).has_value(), "Could not roll history");
        }
        Require(history.Find(handle) &&
                    history.DeliverWork(handle, first.sceneGraph.id, Frame(1).work) &&
                    !history.Find(handle) && !history.Pending(),
                "An unpinned late delivery survived retirement");
    }

    void CheckReaderCompetition(bool holdFirst, size_t pins, bool shortSnapshot = false)
    {
        constexpr WindowPlan plan{2, 1, 3, 10};
        constexpr std::array<Entry, 1> dictionary{};
        auto budget = kBudget;
        budget.pins = pins;
        budget.snapshotBytes = sizeof(Snapshot) + sizeof(Entry) + plan.members * sizeof(Sample) -
                               (shortSnapshot ? 1 : 0);
        History history(kRun, kGeneration, budget, dictionary);
        auto original = Frame(1);
        original.work = {Availability::Pending};
        const auto selected = history.Append(original).value();
        const auto before = history.Head();
        const bool enough = pins >= plan.members + 1;
        bool held = false;
        if (holdFirst)
        {
            held = history.Hold(selected);
            Require(held, "First selection rejected");
        }
        std::optional<MeasurementWindow> window;
        try
        {
            window.emplace(history, plan);
        }
        catch (const std::invalid_argument&)
        {
            // A failed preflight must leave the original owner and in-flight work intact.
        }
        Require(window.has_value() == (!shortSnapshot && (enough || !holdFirst)) &&
                    history.Head() == before && history.Pending() == 1,
                "Window admission changed history before warmup");
        if (!holdFirst)
        {
            held = history.Hold(selected);
            Require(held == enough, "Hold stole or lost a measurement reservation");
        }
        Require(history.PinsAvailable() == pins - held - (window ? plan.members : 0),
                "Incorrect shared pin charge");
        if (window)
        {
            Require(window->State() == WindowState::Warmup, "Missing warmup");
            for (uint64_t i = 2; i <= 4; ++i)
            {
                window->Observe(history.Append(Frame(i)).value());
            }
            Require(window->Collect(1) && window->Report().data->members.size() == plan.members &&
                        window->Report().data->members.front().sequence == 3,
                    "Competing reader changed the measured members");
        }
        else
        {
            Require(history.CanFreeze(plan.members) == !shortSnapshot,
                    "A refused window consumed snapshot bytes");
        }
        Require(history.DeliverWork(selected, original.sceneGraph.id, Frame(1).work) &&
                    !history.Pending(),
                "Lost the pending delivery");
        if (held)
        {
            Require(history.Find(selected) &&
                        history.Find(selected)->work.state == Availability::Available,
                    "Selection lost its own delivery");
            history.Release(selected);
        }
        window.reset();
        Require(history.PinsAvailable() == pins &&
                    history.CanFreeze(plan.members) == !shortSnapshot,
                "Readers leaked pin or snapshot capacity");
        MeasurementWindow again(history, {shortSnapshot ? 1u : plan.members, 0, 2, 10});
    }

    void CheckPinTransfer()
    {
        auto budget = kBudget;
        budget.history = 1;
        History history(kRun, kGeneration, budget);
        const auto old = history.Append(Frame(1)).value();
        Require(history.Hold(old), "Initial Hold failed");
        MeasurementWindow window(history, {1, 0, 1, 10});
        const auto next = history.Append(Frame(2)).value();
        auto stale = next;
        ++stale.key.dictionary;
        Require(!history.PinsAvailable() && !history.ReplaceHold(old, stale) && history.Find(old) &&
                    history.ReplaceHold(old, next) && !history.Find(old) &&
                    !history.PinsAvailable(),
                "Selection transfer lost its reserved pin");
        window.Observe(next);
        history.Release(next);
        Require(history.PinsAvailable() == 1 && window.Collect(1) &&
                    history.PinsAvailable() == budget.pins,
                "Transferring Hold displaced a measurement member");
    }

    void CheckAnchors()
    {
        History history(kRun, kGeneration, kBudget);
        auto rejected = Independent(1, "Clear / Red");
        rejected.sceneGraph = {};
        rejected.color = 0;
        rejected.attempt = Attempt::Rejected;
        rejected.valid = false;
        const auto attempt = history.Append(rejected).value();
        MeasurementWindow operations(history, {1, 0, 1, 10, Anchor::Operation, false});
        operations.Observe(attempt);
        Require(operations.Collect(1) && operations.Size() == 1 &&
                    operations.Report().data->members.front().key == attempt.key &&
                    AnalyzeMeasurement(operations).coverage.excluded == 1,
                "An operation without a graph was dropped or counted as valid");
        MeasurementWindow outputs(history, {1, 0, 3, 10, Anchor::Output});
        MeasurementWindow independent(history, {1, 0, 2, 10, Anchor::Independent});
        outputs.Observe(attempt);
        independent.Observe(attempt);
        auto skipped = Independent(2, "Clear / Red");
        skipped.acquireSkip = AcquireSkip::NotReady;
        const auto graph = history.Append(skipped).value();
        outputs.Observe(graph);
        independent.Observe(graph);
        Require(independent.Collect(1) && independent.Attempts() == 2 &&
                    independent.Failures() == 1 && independent.Size() == 1 &&
                    independent.Report().data->members.front().key == graph.key &&
                    AnalyzeMeasurement(independent).Success(),
                "An independent submission required an output or counted a missing graph");
        auto submitted = Independent(3, "Clear / Red");
        submitted.outputGraph.id = {8, 9, kRun + 4, 1, 1};
        submitted.outputGraph.attempt = Attempt::Submitted;
        submitted.producerPoint = submitted.sceneGraph.id.point;
        submitted.producerColor = submitted.color;
        submitted.presentation = Presentation::Presented;
        submitted.work.state = Availability::BudgetFull;
        outputs.Observe(history.Append(submitted).value());
        Require(outputs.Collect(1) && outputs.Attempts() == 3 && outputs.Failures() == 2 &&
                    outputs.Size() == 1 &&
                    outputs.Report().data->members.front().key == submitted.key &&
                    Summarize(*outputs.Report().data, outputs.Plan()).complete,
                "Missing optional work or absent output changed the anchor");
        MeasurementWindow exhausted(history, {1, 0, 1, 10, Anchor::Independent});
        exhausted.Observe(history.Append(Frame(4)).value());
        Require(exhausted.Reason() == StopReason::AttemptLimit && !exhausted.Size(),
                "An unrelated graph extended an exhausted window");
    }
}

int main(int argc, char** argv)
try
{
    if (argc == 2 && std::string_view(argv[1]) == "--replay")
    {
        Replay();
        return 0;
    }
    Require(argc == 1, "Expected no arguments or --replay");
    CheckAdmissionAndDelivery();
    CheckCpuCopy();
    CheckStrictDeadline();
    CheckChanges();
    CheckBudgets();
    CheckRepeatedRecovery();
    CheckIncremental(3);
    CheckIncremental(1000);
    CheckWindow();
    CheckRankLookup();
    CheckFailedPresentation();
    CheckCutoff();
    CheckIndependentChanges();
    CheckIndependentCutoffs();
    CheckReservations();
    CheckPinTransfer();
    for (bool holdFirst : {true, false})
    {
        CheckReaderCompetition(holdFirst, 3);
        CheckReaderCompetition(holdFirst, 2);
    }
    CheckReaderCompetition(true, 3, true);
    CheckAnchors();
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
