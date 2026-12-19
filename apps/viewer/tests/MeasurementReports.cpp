#include <origo/app/MeasurementReport.h>
#include <origo/core/Require.h>
#include <origo/profiling/MeasurementSummary.h>

#include <iostream>
#include <nlohmann/json.hpp>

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
        result.validBits = 8;
        result.nanosecondsPerTick = 1;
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

    void Write(const std::filesystem::path& file, const MeasurementWindow& window, bool expected)
    {
        const nlohmann::json device{{"backend", "controlled"}};
        const nlohmann::json workload{{"event", "controlled"}};
        const origo::app::MeasurementSource source{"fixture", "graph",    device,
                                                   workload,  kBytes * 2, 10};
        Require(origo::app::WriteMeasurementReport(file, window, source) == expected,
                "Unexpected export verdict");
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
                sample.sceneGraph.state = Availability::Unsupported;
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

    void CheckOutput(const std::filesystem::path& directory)
    {
        History history(kRun, 1, kBudget);
        MeasurementWindow window(history, {2, 0, 3, 10, Anchor::Output, false, true});
        window.Observe(history.Append(Member(1)).value());
        auto first = Member(2);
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
        Write(directory / "independent.json", window, true);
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
        a.work.state = b.work.state = Availability::Pending;
        const auto first = publish(a);
        const auto second = publish(b);

        auto c = Member(3);
        c.revision = a.revision;
        c.work.state = Availability::BudgetFull;
        AddOutput(c, Presentation::OutOfDate);
        publish(c);
        auto cancelled = Member(4);
        cancelled.outputGraph.attempt = Attempt::Rejected;
        cancelled.outputGraph.state = Availability::Rejected;
        cancelled.valid = false;
        publish(cancelled);
        auto invalid = Member(5);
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
    CheckCoverage(directory);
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
