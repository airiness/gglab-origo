#include "WorkGraphChecks.h"

#include <origo/core/Require.h>

#include <algorithm>
#include <format>
#include <iostream>

namespace origo::render::test
{
    WorkBarrierFailure::WorkBarrierFailure(const SceneGraphDiagnostics& snapshot,
                                           WorkDependency required)
        : std::runtime_error(std::format(
              "Missing work barrier for {}: {} -> {}",
              snapshot.graph.resources.at(required.resource).name,
              snapshot.graph.passes.at(required.producer).name,
              required.consumer ? snapshot.graph.passes.at(*required.consumer).name : "HostRead")),
          dependency(required)
    {
    }

    namespace
    {
        namespace rg = rendergraph;
        using core::Require;

        // These are independent expectations, not values read from the production planner.
        constexpr uint64_t kItemBytes = 16;
        constexpr uint32_t kThreads = 64;
        constexpr size_t kViewInputs = 1 + 4;
        constexpr size_t kList = kViewInputs;
        constexpr size_t kCounts = kList + 1;
        constexpr size_t kDiagnostics = kCounts + 1;
        constexpr size_t kRecords = kDiagnostics + 1;
        constexpr rhi::AccessScope kComputeUav{rhi::PipelineStage::ComputeShader,
                                               rhi::Access::ShaderReadWrite};
        constexpr rhi::AccessScope kComputeRead{rhi::PipelineStage::ComputeShader,
                                                rhi::Access::ShaderRead};
        constexpr rhi::AccessScope kCopyRead{rhi::PipelineStage::Copy, rhi::Access::CopyRead};
        constexpr rhi::AccessScope kCopyWrite{rhi::PipelineStage::Copy, rhi::Access::CopyWrite};
        constexpr rhi::AccessScope kHostRead{rhi::PipelineStage::Host, rhi::Access::HostRead};

        uint32_t Groups(uint32_t count)
        {
            return 1 + (count - 1) / kThreads;
        }

        const rg::RecordedCommand& Command(const SceneGraphDiagnostics& snapshot,
                                           std::string_view name)
        {
            const auto& commands = snapshot.run.commands;
            const auto it = std::ranges::find(commands, name, &rg::RecordedCommand::name);
            Require(it != commands.end(), "Missing scene command");
            return *it;
        }

        const rg::RecordedCommand& Dispatch(const SceneGraphDiagnostics& snapshot,
                                            std::string_view name, uint32_t groups, size_t bindings)
        {
            const auto& command = Command(snapshot, name);
            Require(std::get<std::array<uint32_t, 3>>(command.arguments) ==
                            std::array{groups, 1u, 1u} &&
                        command.accesses.size() == bindings &&
                        snapshot.graph.passes.at(command.pass).kind == rg::PassKind::Compute &&
                        snapshot.graph.passes.at(command.pass).accesses.size() == bindings,
                    "Incorrect work dispatch or binding count");
            for (size_t i = 0; i < bindings; ++i)
            {
                Require(std::ranges::count(command.accesses, i) == 1, "Unbound work access");
            }
            return command;
        }

        bool Follows(const rg::PlannedAccess& read, const rg::PlannedAccess& write,
                     rg::PassIndex producer)
        {
            return read.input == write.output && read.ranges.size() == 1 &&
                   read.ranges == write.ranges && read.sources.size() == 1 &&
                   read.sources[0].producer == producer &&
                   read.sources[0].version == read.input.version &&
                   read.sources[0].range == read.ranges[0];
        }

        bool Covers(rhi::AccessScope available, rhi::AccessScope required)
        {
            return available == required || (required.access == rhi::Access::ShaderRead &&
                                             available.access == required.access &&
                                             rhi::IsShaderReadStages(available.stage) &&
                                             (available.stage & required.stage) == required.stage);
        }

        void CheckBarrier(const SceneGraphDiagnostics& snapshot, const rg::PlannedAccess& access,
                          rg::PassIndex producer, std::optional<rg::PassIndex> consumer,
                          rhi::AccessScope source, rhi::AccessScope destination)
        {
            const auto& passes = snapshot.run.passes;
            const auto first = std::ranges::find(passes, producer);
            const auto last = consumer ? std::ranges::find(passes, *consumer) : passes.end();
            Require(first < last && (!consumer || last != passes.end()),
                    "Work dependency was not executed in order");

            // A shared barrier can precede the reader, but must follow this version's writer.
            const auto covers = [&](const rg::RecordedBarrier& recorded)
            {
                const auto& barrier = recorded.barrier;
                if (recorded.capture || recorded.afterCopy || barrier.texture ||
                    barrier.resource != access.input.resource ||
                    barrier.physicalRange != access.ranges.at(0) ||
                    !Covers(barrier.source, source) || !Covers(barrier.destination, destination))
                {
                    return false;
                }
                if (!barrier.beforePass)
                {
                    return !consumer;
                }
                const auto before = std::ranges::find(passes, *barrier.beforePass);
                return before != passes.end() && first < before && before <= last;
            };
            if (!std::ranges::any_of(snapshot.run.barriers, covers))
            {
                throw WorkBarrierFailure(
                    snapshot, {access.input.resource, producer, consumer, source, destination});
            }
        }

        void CheckCompactGraph(const SceneGraphDiagnostics& snapshot,
                               const rg::RecordedCommand* build, uint32_t instances, uint32_t maps,
                               const CompactOptions& options, bool readback)
        {
            const auto& graph = snapshot.graph;
            const auto logical = options.capacity.value_or(maps);
            const auto copied = logical + (options.guard ? 1u : 0u);
            const auto entries = std::max(1u, copied);
            const auto groups =
                options.preserve ? 1u : Groups(std::max(entries, options.record ? instances : 0u));
            const auto& clear = Dispatch(snapshot, "Clear compact work", groups,
                                         options.preserve ? 2
                                         : options.record ? 4
                                                          : 3);
            const auto& append = Dispatch(snapshot, "Append work", Groups(instances),
                                          options.record ? kRecords + 1 : kDiagnostics + 1);
            const auto& finish = Dispatch(snapshot, "Finalize work", 1, 2);
            const auto& init = graph.passes.at(clear.pass).accesses;
            const auto& generate = graph.passes.at(append.pass).accesses;
            const auto& finalize = graph.passes.at(finish.pass).accesses;
            if (build)
            {
                const auto& fixed = graph.passes.at(build->pass).accesses;
                for (size_t i = 0; i < kViewInputs; ++i)
                {
                    Require(generate[i].input == fixed[i].input &&
                                generate[i].ranges == fixed[i].ranges &&
                                generate[i].use == fixed[i].use &&
                                generate[i].mode == rg::AccessMode::Read,
                            "Append must read the same view and scattered tables as fixed work");
                }
            }
            const auto& list = generate[kList];
            Require(list.mode == rg::AccessMode::ReadWrite && list.ranges.size() == 1 &&
                        std::get<rhi::BufferRange>(list.ranges[0]) ==
                            rhi::BufferRange{0, kItemBytes * entries} &&
                        std::get<rhi::BufferDesc>(graph.resources.at(list.input.resource).spec)
                                .sizeBytes == kItemBytes * entries &&
                        (!options.preserve ||
                         (list.sources.size() == 1 && list.sources[0].importedRevision)),
                    "Append must cover the physical list and preserve imported contents");
            const auto firstOutput = options.preserve ? kCounts : kList;
            for (size_t i = 0; i < init.size(); ++i)
            {
                const auto& output = generate[firstOutput + i];
                Require(init[i].coverage == rg::WriteCoverage::FullOverwrite &&
                            init[i].mode == rg::AccessMode::Write &&
                            init[i].use.usage == rg::Usage::StructuredUav &&
                            init[i].use.stages == kComputeUav.stage && output.use == init[i].use &&
                            output.mode == rg::AccessMode::ReadWrite &&
                            Follows(output, init[i], clear.pass),
                        "Append lost an initialized UAV version");
                CheckBarrier(snapshot, output, clear.pass, append.pass, kComputeUav, kComputeUav);
            }
            Require(Follows(finalize[0], generate[kCounts], append.pass) &&
                        finalize[0].mode == rg::AccessMode::Read &&
                        finalize[0].use.usage == rg::Usage::ShaderResource &&
                        finalize[0].use.stages == kComputeRead.stage &&
                        finalize[1].mode == rg::AccessMode::Write &&
                        finalize[1].use.usage == rg::Usage::StructuredUav &&
                        finalize[1].use.stages == kComputeUav.stage &&
                        finalize[1].coverage == rg::WriteCoverage::FullOverwrite,
                    "Finalize must read synchronized raw counts and write the entire bucket");
            CheckBarrier(snapshot, finalize[0], append.pass, finish.pass, kComputeUav,
                         kComputeRead);

            uint64_t bytes = 0;
            const auto checkCopy = [&](std::string_view name, const rg::PlannedAccess& source,
                                       rg::PassIndex producer, uint64_t size)
            {
                const auto it = std::ranges::find(graph.passes, name, &rg::PlannedPass::name);
                Require(it != graph.passes.end() && it->kind == rg::PassKind::Copy &&
                            it->accesses.size() == 2,
                        "Missing work copy pass");
                const auto& read = it->accesses[0];
                const auto& write = it->accesses[1];
                const auto pass = static_cast<rg::PassIndex>(it - graph.passes.begin());
                Require(Follows(read, source, producer) && read.mode == rg::AccessMode::Read &&
                            read.use.usage == rg::Usage::CopySource &&
                            std::get<rhi::BufferRange>(read.ranges[0]) ==
                                rhi::BufferRange{0, size} &&
                            write.ranges == read.ranges && write.mode == rg::AccessMode::Write &&
                            write.coverage == rg::WriteCoverage::FullOverwrite &&
                            write.use.usage == rg::Usage::CopyDestination &&
                            std::ranges::any_of(graph.exports,
                                                [&](const auto& host)
                                                {
                                                    return host.mode == rg::AccessMode::Read &&
                                                           Follows(host, write, pass) &&
                                                           host.use.usage == rg::Usage::HostRead;
                                                }),
                        "Readback did not copy and export the final work range");
                CheckBarrier(snapshot, read, producer, pass, kComputeUav, kCopyRead);
                CheckBarrier(snapshot, write, pass, {}, kCopyWrite, kHostRead);
                bytes += size;
            };
            if (!build)
            {
                const auto absent = [&](std::string_view name)
                {
                    return std::ranges::find(graph.passes, name, &rg::PlannedPass::name) ==
                           graph.passes.end();
                };
                const auto hosts =
                    std::ranges::count_if(graph.exports, [](const auto& access)
                                          { return access.use.usage == rg::Usage::HostRead; });
                const auto probes = std::ranges::count(graph.passes, "Copy scene probe result",
                                                       &rg::PlannedPass::name);
                Require(absent("Clear fixed work") && absent("Build fixed work") &&
                            absent("Copy fixed work") && absent("Copy compact work") &&
                            absent("Copy work instance data") &&
                            hosts == probes + (readback ? 3 : 0),
                        "Unexpected statistics work or observation");
                for (const auto* access :
                     {&generate[kCounts], &generate[kDiagnostics], &finalize[1]})
                {
                    Require(access->ranges.size() == 1 &&
                                std::get<rhi::BufferRange>(access->ranges[0]) ==
                                    rhi::BufferRange{0, 16},
                            "Incorrect statistics resource range");
                }
                if (!readback)
                {
                    Require(absent("Copy work counts") && absent("Copy work diagnostics") &&
                                absent("Copy work bucket"),
                            "BudgetFull copied work");
                    std::cout
                        << "Statistics graph: BudgetFull dispatches=3 bindings=3/8/2 copies=0\n";
                    return;
                }
            }
            else
            {
                checkCopy("Copy fixed work", graph.passes.at(build->pass).accesses.back(),
                          build->pass, kItemBytes * maps);
            }
            if (build && copied)
            {
                checkCopy("Copy compact work", list, append.pass, kItemBytes * copied);
            }
            else
            {
                Require(std::ranges::find(graph.passes, "Copy compact work",
                                          &rg::PlannedPass::name) == graph.passes.end(),
                        "A dummy item was copied");
            }
            if (options.record)
            {
                checkCopy("Copy work instance data", generate[kRecords], append.pass,
                          kItemBytes * instances);
            }
            else
            {
                Require(std::ranges::find(graph.passes, "Copy work instance data",
                                          &rg::PlannedPass::name) == graph.passes.end(),
                        "Ordinary work copied reservation data");
            }
            checkCopy("Copy work counts", generate[kCounts], append.pass, kItemBytes);
            checkCopy("Copy work diagnostics", generate[kDiagnostics], append.pass, kItemBytes);
            checkCopy("Copy work bucket", finalize[1], finish.pass, kItemBytes);
            std::cout << (build ? "Work graph: " : "Statistics graph: ")
                      << "clear/append/finalize passes=" << clear.pass << '/' << append.pass << '/'
                      << finish.pass << " groups=" << groups << '/' << Groups(instances)
                      << "/1 counts=" << finalize[0].input.resource << ':'
                      << finalize[0].input.version << " I/M/C=" << instances << '/' << maps << '/'
                      << logical << " listBytes=" << kItemBytes * entries
                      << " preserve=" << options.preserve << " guard=" << options.guard
                      << " record=" << options.record
                      << " hostCopies=" << (build ? 4 + (copied != 0) + options.record : 3)
                      << " bytes=" << bytes << '\n';
        }

        void CheckInputs(const SceneGraphDiagnostics& snapshot, const ScenePublishReceipt& receipt,
                         const rg::RecordedCommand& command, uint64_t draws)
        {
            const auto& inputs = snapshot.graph.passes.at(command.pass).accesses;
            for (size_t i = 0; i < kViewInputs; ++i)
            {
                const auto& input = inputs[i];
                Require(input.use.stages == rhi::PipelineStage::ComputeShader &&
                            input.mode == rg::AccessMode::Read,
                        "Generation did not bind the frozen root and every scene table");
                if (i && receipt.uploadCounts[i - 1])
                {
                    Require(input.input.version > 0 && !input.sources.empty() &&
                                input.sources.front().producer &&
                                snapshot.graph.passes.at(*input.sources.front().producer)
                                    .name.starts_with("Scatter scene table"),
                            "Generation did not read the scattered table");
                }
            }
            if (!draws)
            {
                return;
            }
            const auto& draw = Command(snapshot, "Draw geometry section");
            const auto& raster = snapshot.graph.passes.at(draw.pass).accesses;
            for (size_t i = 0; i < kViewInputs; ++i)
            {
                const auto& input = inputs[i];
                const auto match =
                    std::ranges::find(raster, input.input, &rg::PlannedAccess::input);
                Require(match != raster.end() && input.ranges == match->ranges &&
                            std::ranges::find(draw.accesses,
                                              static_cast<size_t>(match - raster.begin())) !=
                                draw.accesses.end(),
                        "Draw and generation did not independently bind the same input version");
            }
        }
    }

    void CheckStatisticsGraph(const SceneViewReceipt& frame, uint32_t instances, uint32_t maps,
                              uint32_t capacity)
    {
        const auto& snapshot = *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(
            frame.publication.graphDiagnostics);
        CheckInputs(snapshot, frame.publication, Command(snapshot, "Append work"),
                    frame.raster.draws);
        CheckCompactGraph(snapshot, nullptr, instances, maps, {.capacity = capacity},
                          frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted);
    }

    void CheckWorkGraph(const FixedWorkSubmission& frame)
    {
        const auto& receipt = frame.publication;
        const auto& snapshot =
            *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(receipt.graphDiagnostics);
        const auto& build =
            Dispatch(snapshot, "Build fixed work", Groups(frame.instances), kViewInputs + 1);
        Dispatch(snapshot, "Clear fixed work", Groups(frame.maps), 1);
        const auto& inputs = snapshot.graph.passes.at(build.pass).accesses;
        Require(inputs.back().mode == rg::AccessMode::ReadWrite,
                "Generation requires the view, four tables and one initialized UAV");
        CheckInputs(snapshot, receipt, build, frame.raster.draws);
        if (ComparesCompact(frame.mode))
        {
            CheckCompactGraph(snapshot, &build, frame.instances, frame.maps, frame.options, true);
        }
        else
        {
            Require(std::ranges::find(snapshot.run.commands, "Append work",
                                      &rg::RecordedCommand::name) == snapshot.run.commands.end(),
                    "Unexpected compact dispatch");
        }
    }
}
