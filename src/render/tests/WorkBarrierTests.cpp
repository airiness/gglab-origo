#include "WorkBarrierTests.h"

#include "WorkGraphChecks.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <format>
#include <iostream>

namespace origo::render::test
{
    namespace
    {
        namespace rg = rendergraph;
        using core::Require;

        rg::PassIndex WorkPass(const SceneGraphDiagnostics& snapshot, std::string_view name)
        {
            const auto& passes = snapshot.graph.passes;
            const auto it = std::ranges::find(passes, name, &rg::PlannedPass::name);
            Require(it != passes.end(), "Missing original work pass");
            return static_cast<rg::PassIndex>(it - passes.begin());
        }

        constexpr rhi::AccessScope kWorkUav{rhi::PipelineStage::ComputeShader,
                                            rhi::Access::ShaderReadWrite};

        template <class Snapshot>
        auto& CopyAccess(Snapshot& snapshot, rg::PassIndex pass, rg::AccessMode mode)
        {
            auto& accesses = snapshot.graph.passes.at(pass).accesses;
            const auto it = std::ranges::find(accesses, mode, &rg::PlannedAccess::mode);
            Require(it != accesses.end(), "Missing copy source or destination");
            return *it;
        }

        WorkDependency CopyRead(const SceneGraphDiagnostics& snapshot, std::string_view name,
                                rg::PassIndex producer)
        {
            const auto copy = WorkPass(snapshot, name);
            const auto& read = CopyAccess(snapshot, copy, rg::AccessMode::Read);
            return {read.input.resource,
                    producer,
                    copy,
                    kWorkUav,
                    {rhi::PipelineStage::Copy, rhi::Access::CopyRead}};
        }

        WorkDependency HostRead(const SceneGraphDiagnostics& snapshot, const WorkDependency& read)
        {
            const auto copy = read.consumer.value();
            const auto& write = CopyAccess(snapshot, copy, rg::AccessMode::Write);
            return {write.input.resource,
                    copy,
                    {},
                    {rhi::PipelineStage::Copy, rhi::Access::CopyWrite},
                    {rhi::PipelineStage::Host, rhi::Access::HostRead}};
        }

        void ExpectDependencyFailure(
            const WorkDependency& expected, const auto& check,
            WorkBarrierFailure::Kind kind = WorkBarrierFailure::Kind::MissingVisibility)
        {
            try
            {
                check();
            }
            catch (const WorkBarrierFailure& error)
            {
                if (error.kind != kind || error.dependency != expected)
                {
                    throw;
                }
                std::cout << "Expected synchronization failure: " << error.what() << '\n';
                return;
            }
            throw std::runtime_error(
                std::format("Accepted broken dependency for resource {}", expected.resource));
        }
    }

    void CheckStatisticsMutations(SceneViewReceipt frame, uint32_t capacity)
    {
        using rhi::Access;
        using rhi::PipelineStage;
        CheckStatisticsGraph(frame, 1, capacity, capacity);
        const auto original = std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
            frame.publication.graphDiagnostics);
        const auto clear = WorkPass(*original, "Clear compact work");
        const auto append = WorkPass(*original, "Append work");
        const auto finish = WorkPass(*original, "Finalize work");
        const auto counts = CopyRead(*original, "Copy work counts", append);
        const auto bucket = CopyRead(*original, "Copy work bucket", finish);
        const auto diagnostics = CopyRead(*original, "Copy work diagnostics", append);
        const WorkDependency initialize{counts.resource, clear, append, kWorkUav, kWorkUav};
        const WorkDependency finalize{counts.resource,
                                      append,
                                      finish,
                                      kWorkUav,
                                      {PipelineStage::ComputeShader, Access::ShaderRead}};
        const auto trial =
            [&](const WorkDependency& expected, const auto& change, bool reject = true)
        {
            // Mutate only the recorded run. The plan still describes a correct submission.
            auto copy = std::make_shared<SceneGraphDiagnostics>(*original);
            auto& barriers = copy->run.barriers;
            const auto matches = [&](const rg::RecordedBarrier& recorded)
            {
                const auto& b = recorded.barrier;
                return !recorded.capture && !recorded.afterCopy &&
                       b.resource == expected.resource &&
                       b.destination.access == expected.destination.access;
            };
            const auto it = std::ranges::find_if(barriers, matches);
            Require(it != barriers.end(), "Missing original work barrier");
            change(barriers, it);
            frame.publication.graphDiagnostics = std::shared_ptr<const SceneGraphDiagnostics>(copy);
            const auto check = [&] { CheckStatisticsGraph(frame, 1, capacity, capacity); };
            if (reject)
            {
                ExpectDependencyFailure(expected, check);
            }
            else
            {
                check();
            }
        };
        const auto remove = [](auto& barriers, auto it) { barriers.erase(it); };
        const auto clearSource = [](auto&, auto it) { it->barrier.source = {}; };
        const auto clearDestination = [](auto&, auto it) { it->barrier.destination = {}; };
        for (const auto& read : {counts, bucket, diagnostics})
        {
            trial(read, remove);
            trial(read, clearDestination);
        }
        trial(counts, clearSource);
        trial(initialize, clearSource);
        trial(finalize, clearDestination);
        trial(HostRead(*original, counts), clearSource);
        trial(HostRead(*original, bucket), clearDestination);
        trial(HostRead(*original, diagnostics), remove);
        trial(finalize,
              [](auto&, auto it) { it->barrier.destination.stage = PipelineStage::VertexShader; });
        trial(counts, [](auto&, auto it) { it->barrier.destination.access = Access::CopyWrite; });
        trial(counts, [](auto&, auto it) { it->barrier.physicalRange = rhi::BufferRange{0, 12}; });
        trial(counts, [](auto&, auto it) { it->barrier.beforePass.reset(); });
        trial(counts, [&](auto&, auto it) { it->barrier.beforePass = append; });
        trial(counts, [&](auto&, auto it) { it->barrier.beforePass = finish; }, false);
        trial(
            finalize,
            [](auto&, auto it)
            {
                it->barrier.destination.stage =
                    PipelineStage::ComputeShader | PipelineStage::VertexShader;
            },
            false);
        std::cout << "Statistics accepted early copy visibility and combined shader stages\n";
    }

    void CheckConsumptionMutations(FixedWorkSubmission frame)
    {
        const auto original = std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
            frame.publication.graphDiagnostics);
        const auto append = WorkPass(*original, "Append work");
        const auto finish = WorkPass(*original, "Finalize work");
        const auto clear = WorkPass(*original, "Clear work checks");
        const auto consume = WorkPass(*original, "Consume work");
        const auto list = CopyRead(*original, "Copy compact work", append);
        const auto bucket = CopyRead(*original, "Copy work bucket", finish);
        const auto diagnostics = CopyRead(*original, "Copy work diagnostics", consume);
        const auto checks = CopyRead(*original, "Copy work checks", consume);
        const auto loads = CopyRead(*original, "Copy work item data", consume);
        const auto check = [&] { CheckWorkGraph(frame); };
        // A change in declaration order does not change content, scope or command bindings.
        auto reordered = std::make_shared<SceneGraphDiagnostics>(*original);
        for (const auto pass : {append, finish, clear, consume})
        {
            auto& accesses = reordered->graph.passes.at(pass).accesses;
            std::ranges::reverse(accesses);
            for (auto& command : reordered->run.commands)
            {
                if (command.pass == pass)
                {
                    for (auto& index : command.accesses)
                    {
                        index = accesses.size() - 1 - index;
                    }
                }
            }
        }
        frame.publication.graphDiagnostics =
            std::shared_ptr<const SceneGraphDiagnostics>(std::move(reordered));
        check();

        const auto remove = [&](const WorkDependency& expected)
        {
            auto copy = std::make_shared<SceneGraphDiagnostics>(*original);
            auto& barriers = copy->run.barriers;
            const auto removed = std::erase_if(
                barriers,
                [&](const rg::RecordedBarrier& recorded)
                {
                    const auto& b = recorded.barrier;
                    // Diagnostics has two UAV-to-UAV edges. Do not remove the one before Append.
                    const bool between = b.beforePass ? expected.consumer &&
                                                            expected.producer < *b.beforePass &&
                                                            *b.beforePass <= *expected.consumer
                                                      : !expected.consumer;
                    return between && !recorded.capture && !recorded.afterCopy &&
                           b.resource == expected.resource && b.source == expected.source &&
                           b.destination == expected.destination;
                });
            Require(removed == 1, "Did not isolate a single consumption barrier");
            frame.publication.graphDiagnostics =
                std::shared_ptr<const SceneGraphDiagnostics>(std::move(copy));
            ExpectDependencyFailure(expected, check);
        };
        constexpr rhi::AccessScope srv{rhi::PipelineStage::ComputeShader, rhi::Access::ShaderRead};
        remove({list.resource, append, consume, kWorkUav, srv});
        remove({bucket.resource, finish, consume, kWorkUav, srv});
        remove({diagnostics.resource, append, consume, kWorkUav, kWorkUav});
        remove({checks.resource, clear, consume, kWorkUav, kWorkUav});
        remove({loads.resource, clear, consume, kWorkUav, kWorkUav});
        for (const auto& edge : {diagnostics, checks, loads})
        {
            remove(edge);
            remove(HostRead(*original, edge));
        }

        // Keep every recorded barrier. Replacing the copy's content provenance alone with
        // the version entering Consume must fail even though it is the same 16 B allocation.
        auto stale = std::make_shared<SceneGraphDiagnostics>(*original);
        auto& read = CopyAccess(*stale, *diagnostics.consumer, rg::AccessMode::Read);
        const auto& accesses = original->graph.passes.at(consume).accesses;
        const auto input =
            std::ranges::find(accesses, std::optional{read.input}, &rg::PlannedAccess::output);
        Require(input != accesses.end() && input->sources.at(0).producer == append &&
                    input->input != read.input && input->ranges == read.ranges,
                "Missing Append diagnostics before consumption");
        read.input = input->input;
        read.sources = input->sources;
        frame.publication.graphDiagnostics =
            std::shared_ptr<const SceneGraphDiagnostics>(std::move(stale));
        ExpectDependencyFailure(diagnostics, check, WorkBarrierFailure::Kind::WrongContent);
    }
}
