#include <origo/app/MeasurementReport.h>
#include <origo/core/Require.h>
#include <origo/profiling/MeasurementSummary.h>

#include <fstream>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>

namespace
{
    using namespace origo::profiling;
    using origo::core::Require;

    constexpr uint64_t kRun = (uint64_t{1} << 54) + 3;
    constexpr uint64_t kFirst = kRun + 1;
    constexpr size_t kMembers = 300;
    constexpr size_t kBytes = 16 * 1024 * 1024;
    constexpr HistoryBudget kBudget{2, 2, kMembers, 4, kBytes, kBytes, 128};

    GpuRecord Timed(uint64_t operation, uint64_t step, uint64_t ticks)
    {
        GpuRecord result;
        result.id = {operation + 1, operation + 2, operation + 3, 7, 4};
        result.attempt = Attempt::Submitted;
        result.state = Availability::Available;
        result.requested = result.actual = TimingDetail::Graph;
        result.collected = step;
        result.collectedNs = 100;
        result.page = 1;
        result.domain = 1;
        result.generation = step;
        result.stage = TimestampStage::AllCommands;
        result.validBits = 8;
        result.nanosecondsPerTick = 1;
        result.ticksPerSecond = 1;
        result.upperBoundNs = 128;
        result.graph = {251, (251 + ticks) % 256, static_cast<double>(ticks)};
        return result;
    }

    Sample Member(uint64_t step)
    {
        Sample sample;
        sample.step = step;
        sample.key = {kRun, 1, kFirst + step * 10};
        sample.attempt = Attempt::Submitted;
        sample.scene = 9;
        sample.sequence = step;
        sample.color = step;
        sample.sceneGraph = Timed(sample.key.operation, step, 10);
        return sample;
    }

    void AddOutput(Sample& sample, Presentation presentation)
    {
        sample.outputGraph = Timed(sample.key.operation + 4, sample.step, 1);
        sample.outputGraph.page = 2;
        sample.producerPoint = sample.sceneGraph.id.point;
        sample.producerColor = sample.color;
        sample.presentation = presentation;
    }

    void Write(const std::filesystem::path& file, const MeasurementWindow& window, bool expected,
               std::string_view mode = "graph")
    {
        const nlohmann::json device{{"backend", "controlled"}};
        const nlohmann::json workload{{"event", "controlled"}};
        const origo::app::MeasurementSource source{"fixture", mode,       device,
                                                   workload,  kBytes * 2, 10};
        Require(origo::app::WriteMeasurementReport(file, window, source) == expected,
                "Unexpected export verdict");
    }

    void CheckPayload(const std::filesystem::path& directory)
    {
        constexpr Entry entries[]{{{"fixture", "operation", 1, Kind::Scope, "tick", "Operation",
                                    "operation", "clock", Aggregation::Distribution, "sampled"},
                                   ValueType::Ticks},
                                  {{"fixture", "items", 1, Kind::Count, "items", "Count",
                                    "operation", "fixture", Aggregation::Sum, "sampled"},
                                   ValueType::Unsigned},
                                  {{"fixture", "delta", 1, Kind::Gauge, "items", "Change",
                                    "operation", "fixture", Aggregation::Last, "sampled"},
                                   ValueType::Signed},
                                  {{"fixture", "ratio", 1, Kind::Gauge, "ratio", "Ratio",
                                    "operation", "fixture", Aggregation::Peak, "sampled"},
                                   ValueType::Real},
                                  {{"fixture", "ready", 1, Kind::Flag, "bool", "Ready", "operation",
                                    "fixture", Aggregation::Raw, "sampled"},
                                   ValueType::Boolean}};
        History history(kRun, 1, kBudget, entries);
        MeasurementWindow window(history, {2, 0, 2, 10});
        auto sample = Member(1);
        sample.sampling = {true, true};
        sample.ticksPerSecond = 1'000'000'000;
        sample.scopeCount = 3;
        sample.diagnostics.clockReads = 6;
        sample.scopes[0] = {0, kNoScope, 101, 150, 25};
        sample.scopes[1] = {0, 0, 105, 115};
        sample.scopes[2] = {0, 0, 120, 135};
        sample.counterCount = 7;
        sample.counters[0] = {1, kNoScope, UINT64_MAX};
        sample.counters[1] = {2, 0, int64_t{-7}};
        sample.counters[2] = {3, 0, 1.25};
        sample.counters[3] = {4, 0, true};
        sample.counters[4] = {1, 1, Unavailable::Overflow};
        sample.counters[5] = {3, 1, Unavailable::Missing};
        sample.counters[6] = {2, 2, INT64_MIN};
        sample.host = HostTiming{100, 50, {2, 10}, {1, 4}, {2, 3}, 1, {1, 12}, {2, 5}};
        sample.reuseWaitPoint = 17;
        sample.sceneGraph.barriers = GpuRecord::BarrierTotals{4, 5, 5};
        sample.sceneGraph.stage = TimestampStage::EndOfPipe;
        sample.sceneGraph.nanosecondsPerTick = 2;
        sample.sceneGraph.ticksPerSecond = 1'000'000'000;
        window.Observe(history.Append(sample).value());
        auto failed = Member(2);
        failed.sceneGraph.state = Availability::ReadFailed;
        failed.sceneGraph.failure = GpuFailure::ReadBackend;
        failed.valid = false;
        failed.sampling = {true, true};
        failed.ticksPerSecond = sample.ticksPerSecond;
        failed.diagnostics = {2, 1, 2, 1, 0, true};
        window.Observe(history.Append(failed).value());
        Require(window.Collect(2), "Payload window did not settle");
        Write(directory / "payload.json", window, false);

        // A JSON library may silently encode a non-finite double as null.
        MeasurementWindow invalid(history, {1, 0, 1, 10});
        sample.key.operation = Member(3).key.operation;
        sample.counters[2].value = std::numeric_limits<double>::infinity();
        invalid.Observe(history.Append(sample).value());
        Require(invalid.Collect(3), "Invalid counter window did not settle");
        const auto path = directory / "nonfinite.json";
        try
        {
            Write(path, invalid, true);
        }
        catch (const std::runtime_error&)
        {
            Require(!std::filesystem::exists(path) &&
                        !std::filesystem::exists(directory / "nonfinite.json.partial"),
                    "Invalid report was published or blocked a retry");
            Write(path, window, false);
            std::filesystem::remove(path);
            return;
        }
        throw std::runtime_error("Non-finite counter was serialized");
    }
    void CheckNonFiniteFields(const std::filesystem::path& directory)
    {
        const auto path = directory / "fields.json";
        const auto partial = directory / "fields.json.partial";
        const auto reject = [&](auto modify)
        {
            History history(kRun, 1, kBudget);
            MeasurementWindow window(history, {1, 0, 1, 10});
            auto sample = Member(1);
            modify(sample);
            window.Observe(history.Append(sample).value());
            Require(window.Collect(1), "Expected a ready member");
            bool refused = false;
            try
            {
                Write(path, window, sample.Eligible());
            }
            catch (const std::runtime_error&)
            {
                refused = true;
            }
            Require(refused && !std::filesystem::exists(path) && !std::filesystem::exists(partial),
                    "Non-finite field escaped or left a partial report");
        };
        reject([](auto& s) { s.worldToView[5] = std::numeric_limits<float>::infinity(); });
        reject([](auto& s) { s.verticalFovRadians = std::numeric_limits<float>::quiet_NaN(); });
        reject(
            [](auto& s)
            {
                s.sceneGraph.count = 1;
                s.sceneGraph.passes[0].body.nanoseconds = std::numeric_limits<double>::infinity();
            });
        reject(
            [](auto& s)
            {
                s.valid = false;
                s.sceneGraph.graph.nanoseconds = std::numeric_limits<double>::quiet_NaN();
            });
    }

    void CheckCoverage(const std::filesystem::path& directory)
    {
        History history(kRun, 1, kBudget);
        MeasurementWindow window(history, {kMembers, 0, kMembers, 10});
        for (uint64_t step = 1; step <= kMembers; ++step)
        {
            auto sample = Member(step);
            if (step == 2 || step == 3)
            {
                sample.sceneGraph.page = sample.sceneGraph.generation = sample.sceneGraph.domain =
                    0;
                sample.sceneGraph.collected = sample.sceneGraph.collectedNs = 0;
                sample.sceneGraph.state = Availability::Unsupported;
                sample.sceneGraph.issue = 1;
                sample.sceneGraph.actual = TimingDetail::Off;
            }
            if (step >= 3 && step <= 7)
            {
                sample.work.state = Availability::BudgetFull;
            }
            else
            {
                const auto count = step == 9 ? 0u : 1u;
                sample.work = {Availability::Available, step, 1, 1, count, count};
                sample.work.collectedNs = 100;
            }
            sample.acquireSkip = AcquireSkip::NotReady;
            window.Observe(history.Append(sample).value());
        }
        Require(window.Collect(1), "Unsettled controlled window");
        Write(directory / "coverage.json", window, false);
    }

    void CheckFixedMembership(const std::filesystem::path& directory)
    {
        // Give both windows the same deliveries and cutoff. Only the substitution control
        // deliberately skips the missing member and admits the extra submission.
        constexpr uint64_t kMissing = 17;
        auto budget = kBudget;
        budget.pins = 2 * kMembers;
        History history(kRun, 1, budget);
        constexpr WindowPlan kPlan{kMembers, 0, kMembers + 1, 10};
        MeasurementWindow fixed(history, kPlan);
        MeasurementWindow substituted(history, kPlan);
        Handle missing{};
        for (uint64_t step = 1; step <= kMembers; ++step)
        {
            auto sample = Member(step);
            if (step == kMissing)
            {
                auto& graph = sample.sceneGraph;
                graph.page = 2; // Keep the reservation live while page 1 is reused.
                graph.state = Availability::Pending;
                graph.collected = graph.collectedNs = 0;
                graph.graph = {};
            }
            const auto handle = history.Append(sample).value();
            fixed.Observe(handle);
            if (step == kMissing)
            {
                missing = handle;
            }
            else
            {
                substituted.Observe(handle);
            }
        }
        Require(!fixed.Collect(1), "Missing timing did not hold the selected window open");
        const auto extra = history.Append(Member(kMembers + 1)).value();
        fixed.Observe(extra);
        substituted.Observe(extra);
        const auto* pending = history.Find(missing);
        Require(pending != nullptr, "Lost the original timing reservation");
        auto failure = pending->sceneGraph;
        failure.state = Availability::ReadFailed;
        failure.failure = GpuFailure::ReadBackend;
        failure.collected = kMembers + 1;
        failure.collectedNs = 100;
        Require(history.DeliverGpu(missing, false, failure) && fixed.Collect(2) &&
                    substituted.Collect(2),
                "Read failure did not settle the original selection");
        Write(directory / "fixed.json", fixed, false);
        Write(directory / "substituted.json", substituted, true);
    }

    void CheckOutput(const std::filesystem::path& directory)
    {
        History history(kRun, 1, kBudget);
        MeasurementWindow window(history, {2, 0, 3, 10, Anchor::Output, false, true});
        window.Observe(history.Append(Member(1)).value());
        auto first = Member(2);
        first.sceneGraph.page = first.sceneGraph.generation = first.sceneGraph.domain = 0;
        first.sceneGraph.collected = first.sceneGraph.collectedNs = 0;
        first.sceneGraph.state = Availability::NotSelected;
        first.sceneGraph.requested = first.sceneGraph.actual = TimingDetail::Off;
        AddOutput(first, Presentation::Suboptimal);
        first.outputGraph.id.graph = first.sceneGraph.id.graph;
        first.outputGraph.id.submission = first.sceneGraph.id.submission;
        window.Observe(history.Append(first).value());
        auto second = Member(3);
        AddOutput(second, Presentation::Pending);
        const auto handle = history.Append(second).value();
        window.Observe(handle);
        Require(!window.Collect(9) && window.Collect(10) &&
                    history.Present(handle, second.outputGraph.id, Presentation::Presented),
                "Late presentation crossed the cutoff");
        Write(directory / "output.json", window, false);
    }

    void CheckIndependent(const std::filesystem::path& directory)
    {
        History history(kRun, 1, kBudget);
        MeasurementWindow window(history, {1, 0, 1, 10, Anchor::Independent});
        auto sample = Member(1);
        sample.scene = sample.sequence = sample.color = 0;
        auto& graph = sample.sceneGraph;
        graph.requested = graph.actual = TimingDetail::Selected;
        graph.target[0] = 'A';
        graph.targetOccurrence = 1;
        graph.count = 1;
        graph.passes[0] = {{'A'}, 7, 1, 0, {252, 2, 6}, 2};
        window.Observe(history.Append(sample).value());
        Require(window.Collect(2), "Independent submission did not seal");
        const auto path = directory / "independent.json";
        const auto partial = directory / "independent.json.partial";
        Require(!std::filesystem::exists(path) && !std::filesystem::exists(partial),
                "Expected a fresh directory for the export collision test");
        for (const auto& occupied : {partial, path})
        {
            std::ofstream(occupied) << "previous";
            bool blocked = false;
            try
            {
                Write(path, window, true, "selected");
            }
            catch (const std::runtime_error&)
            {
                blocked = true;
            }
            std::ifstream original(occupied, std::ios::binary);
            std::string contents;
            std::getline(original, contents, '\0');
            Require(blocked && original.eof() && contents == "previous" &&
                        !std::filesystem::exists(occupied == path ? partial : path),
                    "Export overwrote an existing file or left a competing report");
            original.close();
            std::filesystem::remove(occupied);
        }
        // Evict the original before retrying. The report reader checks the frozen submission.
        for (size_t i = 1; i <= kBudget.history; ++i)
        {
            Require(history.Append(Member(i + 1)).has_value(), "Could not advance live history");
        }
        Write(path, window, true, "selected");
        Require(!std::filesystem::exists(partial), "Successful retry left a partial report");
    }

    // Export the same members at two cutoffs. Both windows consume the original handles.
    void CheckHandoff(const std::filesystem::path& directory)
    {
        History history(kRun, 1, kBudget);
        constexpr size_t kCount = 5;
        MeasurementWindow early(history, {kCount, 0, kCount, 10});
        MeasurementWindow late(history, {kCount, 0, kCount, 20});
        const auto publish = [&](Sample& sample)
        {
            const auto handle = history.Append(sample).value();
            early.Observe(handle);
            late.Observe(handle);
            return handle;
        };
        auto a = Member(1);
        a.revision = 7;
        a.verticalFovRadians = 0.8f;
        AddOutput(a, Presentation::Presented);
        auto b = Member(2);
        b.revision = a.revision;
        b.verticalFovRadians = 1.0f;
        b.acquireSkip = AcquireSkip::NotReady;
        auto ta = a.sceneGraph;
        auto tb = b.sceneGraph;
        // Separate query pages can remain outstanding at the same time.
        tb.page = b.sceneGraph.page = 3;
        ta.collected = tb.collected = 5;
        a.sceneGraph.state = b.sceneGraph.state = Availability::Pending;
        a.sceneGraph.collected = a.sceneGraph.collectedNs = 0;
        b.sceneGraph.collected = b.sceneGraph.collectedNs = 0;
        a.work.state = b.work.state = Availability::Pending;
        const auto first = publish(a);
        const auto second = publish(b);

        auto c = Member(3);
        c.sceneGraph.page = 4; // Both earlier pages are still pending.
        c.revision = a.revision;
        c.work.state = Availability::BudgetFull;
        AddOutput(c, Presentation::OutOfDate);
        publish(c);
        auto cancelled = Member(4);
        cancelled.sceneGraph.page = c.sceneGraph.page;
        cancelled.outputGraph.attempt = Attempt::Rejected;
        cancelled.outputGraph.state = Availability::Rejected;
        cancelled.valid = false;
        publish(cancelled);
        auto invalid = Member(5);
        invalid.sceneGraph.page = c.sceneGraph.page;
        invalid.detailed = true;
        invalid.work = {Availability::FailedValidation, 5, 9, 9, 25, 8, 17, 1, true};
        invalid.work.collectedNs = 110;
        publish(invalid);

        WorkRecord work{Availability::Available, 5, 9, 9, 25, 25};
        work.collectedNs = 120;
        Require(!history.DeliverWork(first, b.sceneGraph.id, work) &&
                    history.DeliverWork(first, a.sceneGraph.id, work) &&
                    history.DeliverGpu(second, false, tb) && early.Collect(10) && !late.Collect(10),
                "Delivery crossed an execution or cutoff");
        Require(history.DeliverGpu(first, false, ta) &&
                    history.DeliverWork(second, b.sceneGraph.id, work) && late.Collect(11) &&
                    !history.Pending(),
                "Late delivery did not settle");
        Write(directory / "early.json", early, false);
        Write(directory / "late.json", late, false);
    }

    void CheckAttempts(const std::filesystem::path& directory)
    {
        History history(kRun, 1, kBudget);
        MeasurementWindow window(history, {3, 0, 3, 10, Anchor::Operation, false});
        auto rejected = Member(1);
        rejected.sceneGraph = {};
        rejected.attempt = Attempt::Rejected;
        rejected.sceneGraph.attempt = Attempt::Rejected;
        rejected.sceneGraph.state = Availability::Rejected;
        rejected.valid = false;
        rejected.sequence = 0;
        window.Observe(history.Append(rejected).value());
        auto sample = Member(2);
        AddOutput(sample, Presentation::Presented);
        window.Observe(history.Append(sample).value());
        auto changed = Member(3);
        ++changed.configuration;
        window.Observe(history.Append(changed).value());
        Write(directory / "changed.json", window, false);
        MeasurementWindow stopped(history, {1, 0, 1, 10});
        stopped.Stop();
        Write(directory / "stopped.json", stopped, false);
    }
}

int main(int argc, char** argv)
try
{
    Require(argc == 2, "Expected a fresh output directory");
    const std::filesystem::path directory(argv[1]);
    CheckNonFiniteFields(directory);
    CheckPayload(directory);
    CheckCoverage(directory);
    CheckFixedMembership(directory);
    CheckOutput(directory);
    CheckIndependent(directory);
    CheckAttempts(directory);
    CheckHandoff(directory);
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
