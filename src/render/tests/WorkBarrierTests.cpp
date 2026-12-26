#include "WorkBarrierTests.h"

#include "WorkGraphChecks.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <format>
#include <iostream>
#include <utility>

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

        template <typename Snapshot>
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

        auto Barrier(SceneGraphDiagnostics& snapshot, const WorkDependency& edge)
        {
            auto& barriers = snapshot.run.barriers;
            const auto matches = [&](const rg::RecordedBarrier& recorded)
            {
                const auto& b = recorded.barrier;
                // The same diagnostics UAV has two consecutive write dependencies.
                const auto boundary = b.beforePass.value_or(snapshot.run.passes.size());
                return !recorded.capture && !recorded.afterCopy && b.resource == edge.resource &&
                       b.source == edge.source && b.destination == edge.destination &&
                       edge.producer < boundary &&
                       boundary <= edge.consumer.value_or(snapshot.run.passes.size());
            };
            const auto it = std::ranges::find_if(barriers, matches);
            Require(it != barriers.end(), "Missing original work visibility");
            return it;
        }

        rg::PlannedAccess& Reader(SceneGraphDiagnostics& snapshot, const WorkDependency& edge)
        {
            auto& accesses = edge.consumer ? snapshot.graph.passes.at(*edge.consumer).accesses
                                           : snapshot.graph.exports;
            const auto it =
                std::ranges::find_if(accesses, [&](const auto& access)
                                     { return access.input.resource == edge.resource; });
            Require(it != accesses.end(), "Missing original dependency reader");
            return *it;
        }

        void ExpectRejection(std::string_view message, const auto& check)
        {
            try
            {
                check();
            }
            catch (const std::runtime_error& error)
            {
                if (message != error.what())
                {
                    throw;
                }
                std::cout << "Expected recording failure: " << message << '\n';
                return;
            }
            throw std::runtime_error(std::format("Accepted invalid recording: {}", message));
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

    void CheckLateTableVisibility(SceneViewReceipt frame, uint32_t maps)
    {
        const auto original = std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
            frame.publication.graphDiagnostics);
        auto trial = std::make_shared<SceneGraphDiagnostics>(*original);
        frame.publication.graphDiagnostics = std::shared_ptr<const SceneGraphDiagnostics>(trial);
        const auto build = WorkPass(*trial, "Build fixed work");
        const auto consume = WorkPass(*trial, "Consume work");
        const auto& resources = trial->graph.resources;
        const auto it = std::ranges::find(resources, "instances", &rg::PlannedResource::name);
        Require(it != resources.end(), "Missing instances table");
        const auto id = static_cast<rg::ResourceIndex>(it - resources.begin());
        const auto& inputs = trial->graph.passes.at(build).accesses;
        const auto input = std::ranges::find_if(inputs, [&](const auto& read)
                                                { return read.input.resource == id; });
        Require(input != inputs.end(), "Missing Build table read");
        constexpr rhi::AccessScope srv{rhi::PipelineStage::ComputeShader, rhi::Access::ShaderRead};
        const WorkDependency edge{id, input->sources.at(0).producer.value(), build, kWorkUav, srv};
        auto& barriers = trial->run.barriers;
        const auto early =
            std::ranges::find_if(barriers,
                                 [&](const auto& entry)
                                 {
                                     return entry.barrier.resource == id &&
                                            entry.barrier.destination.access == srv.access &&
                                            entry.barrier.source == kWorkUav;
                                 });
        Require(early != barriers.end(), "Missing original instance visibility");
        auto late = *early;
        early->barrier.destination.stage = rhi::PipelineStage::VertexShader;
        late.barrier.beforePass = consume;
        late.barrier.destination = srv;
        barriers.push_back(std::move(late));
        ExpectDependencyFailure(edge, [&] { CheckDetailedGraph(frame, 1, maps, maps); });
    }

    void CheckDetailedMutations(SceneViewReceipt frame, uint32_t instances, uint32_t maps,
                                uint32_t capacity)
    {
        const auto original = std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
            frame.publication.graphDiagnostics);
        auto trial = std::make_shared<SceneGraphDiagnostics>(*original);
        frame.publication.graphDiagnostics = std::shared_ptr<const SceneGraphDiagnostics>(trial);
        Require(trial->run.captures.empty() && trial->graph.synchronization.observations.empty() &&
                    std::ranges::none_of(trial->run.barriers, [](const auto& entry)
                                         { return entry.capture || entry.afterCopy; }),
                "Work dependencies need an independent recording without capture copies");
        const auto check = [&] { CheckDetailedGraph(frame, instances, maps, capacity); };
        check();
        const auto pass = [&](std::string_view name) { return WorkPass(*trial, name); };
        const auto fixed = pass("Clear fixed work");
        const auto build = pass("Build fixed work");
        const auto compact = pass("Clear compact work");
        const auto append = pass("Append work");
        const auto finish = pass("Finalize work");
        const auto clear = pass("Clear work checks");
        const auto consume = pass("Consume work");
        constexpr rhi::AccessScope srv{rhi::PipelineStage::ComputeShader, rhi::Access::ShaderRead};
        const auto edge = [&](std::string_view resource, rg::PassIndex from, rg::PassIndex to,
                              rhi::AccessScope destination = kWorkUav)
        {
            const auto& resources = trial->graph.resources;
            const auto it = std::ranges::find(resources, resource, &rg::PlannedResource::name);
            Require(it != resources.end(), "Missing original Detailed resource");
            return WorkDependency{static_cast<rg::ResourceIndex>(it - resources.begin()), from, to,
                                  kWorkUav, destination};
        };
        const auto list = edge("Compact work", append, consume, srv);
        const auto diagnostics = edge("Work diagnostics", append, consume);
        auto& plan = trial->graph.synchronization;
        const auto savedPlan = std::exchange(plan, {});
        ExpectDependencyFailure(edge("Fixed geometry work", fixed, build), check);
        plan = savedPlan;
        const auto challenge = [&](const WorkDependency& dependency)
        {
            // Remove just this recorded edge, leaving the synchronization plan intact.
            auto& barriers = trial->run.barriers;
            const auto it = Barrier(*trial, dependency);
            auto saved = std::move(*it);
            const auto next = barriers.erase(it);
            std::cout << "Omit recorded barrier only. ";
            ExpectDependencyFailure(dependency, check);
            barriers.insert(next, std::move(saved));

            // Exercise the plan and its precise access links separately from the recording.
            const auto& recorded = Barrier(*trial, dependency)->barrier;
            const auto found =
                std::ranges::find(plan.barriers, recorded.hazards, &rg::PlannedBarrier::hazards);
            Require(found != plan.barriers.end(), "Missing original planned barrier");
            auto& planned = *found;
            const auto links = std::exchange(planned.hazards, {});
            ExpectDependencyFailure(dependency, check);
            planned.hazards = links;
            auto& hazard = plan.hazards.at(links.at(0));
            ++hazard.later.access;
            ExpectDependencyFailure(dependency, check);
            --hazard.later.access;

            // Conversely, valid visibility for the right allocation cannot redeem a stale
            // version or a source from the wrong writer.
            auto& read = Reader(*trial, dependency);
            auto& source = read.sources.at(0);
            const auto producer =
                std::exchange(source.producer, dependency.consumer.value_or(append));
            ExpectDependencyFailure(dependency, check, WorkBarrierFailure::Kind::WrongContent);
            source.producer = producer;
            --read.input.version;
            ExpectDependencyFailure(dependency, check, WorkBarrierFailure::Kind::WrongContent);
            ++read.input.version;
        };
        for (const auto& dependency :
             {edge("Fixed geometry work", fixed, build), edge("Compact work", compact, append),
              edge("Work counts", compact, append), edge("Work diagnostics", compact, append),
              edge("Work counts", append, finish, srv), list,
              edge("Work bucket", finish, consume, srv), edge("Work checks", clear, consume),
              diagnostics})
        {
            challenge(dependency);
        }
        const bool copied = frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted;
        if (copied)
        {
            for (const auto& dependency : {CopyRead(*trial, "Copy fixed work", build),
                                           CopyRead(*trial, "Copy compact work", append),
                                           CopyRead(*trial, "Copy work counts", append),
                                           CopyRead(*trial, "Copy work bucket", finish),
                                           CopyRead(*trial, "Copy work checks", consume),
                                           CopyRead(*trial, "Copy work diagnostics", consume)})
            {
                challenge(dependency);
                challenge(HostRead(*trial, dependency));
            }
        }

        // No later copy is needed to detect a non-advancing read/write or an incorrect
        // final version, including when diagnostics and checks have no subsequent users.
        auto& update = Reader(*trial, diagnostics);
        const auto output = std::exchange(update.output, update.input);
        ExpectRejection("Work update did not advance its buffer version", check);
        update.output = output;
        auto& final = trial->graph.finalContents.at(diagnostics.resource).at(0);
        final.producer = append;
        ExpectRejection("Final work contents do not match the last writer", check);
        final.producer = consume;

        auto& commands = trial->run.commands;
        const auto command = std::ranges::find(commands, consume, &rg::RecordedCommand::pass);
        Require(command != commands.end(), "Missing original consumer");
        auto& bindings = command->accesses;
        std::swap(bindings.back(), bindings[bindings.size() - 2]);
        ExpectRejection("Wrong recorded work binding", check);
        std::swap(bindings.back(), bindings[bindings.size() - 2]);
        auto& groups = std::get<std::array<uint32_t, 3>>(command->arguments);
        --groups[0];
        ExpectRejection("Incorrect work dispatch or binding count", check);
        ++groups[0];
        auto& read = Reader(*trial, list);
        read.use.stages = rhi::PipelineStage::VertexShader;
        ExpectRejection("Work reader must bind a compute SRV", check);
        read.use.stages = rhi::PipelineStage::ComputeShader;

        auto& visibility = Barrier(*trial, list)->barrier;
        const auto range = visibility.physicalRange;
        visibility.physicalRange = rhi::BufferRange{0, 16};
        ExpectDependencyFailure(list, check);
        visibility.physicalRange = range;
        visibility.beforePass = append;
        ExpectDependencyFailure(list, check);
        visibility.beforePass = finish;
        visibility.destination.stage = rhi::PipelineStage::VertexShader;
        ExpectDependencyFailure(list, check);
        visibility.destination.stage =
            rhi::PipelineStage::VertexShader | rhi::PipelineStage::ComputeShader;
        check();
        std::cout << "Detailed accepted early merged list visibility; copies=" << copied << '\n';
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
            for (auto& hazard : reordered->graph.synchronization.hazards)
            {
                for (auto* location : {&hazard.earlier, &hazard.later})
                {
                    if (location->boundary == rg::Boundary::Pass && location->index == pass)
                    {
                        location->access = accesses.size() - 1 - location->access;
                    }
                }
            }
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
            barriers.erase(Barrier(*copy, expected));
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
