#include "WorkGraphChecks.h"

#include <origo/core/Require.h>
#include <origo/render/test/WorkBudget.h>

#include <algorithm>
#include <format>
#include <iostream>

namespace origo::render::test
{
    WorkBarrierFailure::WorkBarrierFailure(const SceneGraphDiagnostics& snapshot,
                                           WorkDependency required, Kind kind)
        : std::runtime_error(std::format(
              "{} for {}: {} -> {}",
              kind == Kind::MissingVisibility ? "Missing work barrier" : "Wrong content source",
              snapshot.graph.resources.at(required.resource).name,
              snapshot.graph.passes.at(required.producer).name,
              required.consumer ? snapshot.graph.passes.at(*required.consumer).name : "HostRead")),
          dependency(required), kind(kind)
    {
    }

    namespace
    {
        namespace rg = rendergraph;
        using core::Require;

        // These are independent expectations, not values read from the production planner.
        constexpr uint32_t kThreads = 64;
        constexpr std::array<std::string_view, 5> kViewResources{
            "Scene View", "instances", "geometries", "materials", "material maps"};
        constexpr auto kViewInputs = kViewResources.size();
        constexpr rg::AccessUse kUav{rg::Usage::StructuredUav, rhi::PipelineStage::ComputeShader};
        constexpr rg::AccessUse kSrv{rg::Usage::ShaderResource, rhi::PipelineStage::ComputeShader};
        constexpr rhi::AccessScope kComputeUav{rhi::PipelineStage::ComputeShader,
                                               rhi::Access::ShaderReadWrite};
        constexpr rhi::AccessScope kComputeRead{rhi::PipelineStage::ComputeShader,
                                                rhi::Access::ShaderRead};
        constexpr rhi::AccessScope kCopyRead{rhi::PipelineStage::Copy, rhi::Access::CopyRead};
        constexpr rhi::AccessScope kCopyWrite{rhi::PipelineStage::Copy, rhi::Access::CopyWrite};
        constexpr rhi::AccessScope kHostRead{rhi::PipelineStage::Host, rhi::Access::HostRead};

        // Pair each version with its actual writer. In particular, diagnostics change hands
        // between Append and Consume while list and bucket remain read-only after generation.
        struct Output
        {
            rg::PassIndex pass;
            const rg::PlannedAccess& access;
        };

        const SceneGraphDiagnostics& Snapshot(const ScenePublishReceipt& receipt)
        {
            const auto& snapshot =
                *std::get<std::shared_ptr<const SceneGraphDiagnostics>>(receipt.graphDiagnostics);
            const auto& run = snapshot.run;
            Require(run.point && run.point->GetValue() == receipt.point.GetValue() &&
                        run.passes.size() == snapshot.graph.passes.size() &&
                        std::ranges::is_sorted(run.commands, {}, &rg::RecordedCommand::pass),
                    "Work run does not match its submission or pass order");
            // The recorder walks the compiled passes once in order. Copy callbacks have no
            // RecordedCommand, so use the completed pass and its recorded barriers as evidence.
            for (size_t i = 0; i < run.passes.size(); ++i)
            {
                Require(run.passes[i] == i, "Missing or reordered scene pass");
            }
            return snapshot;
        }

        bool Absent(const SceneGraphDiagnostics& snapshot, std::string_view name)
        {
            return std::ranges::find(snapshot.graph.passes, name, &rg::PlannedPass::name) ==
                       snapshot.graph.passes.end() &&
                   std::ranges::find(snapshot.run.commands, name, &rg::RecordedCommand::name) ==
                       snapshot.run.commands.end();
        }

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
            const auto& pass = snapshot.graph.passes.at(command.pass);
            Require(
                groups &&
                    std::get<std::array<uint32_t, 3>>(command.arguments) ==
                        std::array{groups, 1u, 1u} &&
                    command.accesses.size() == bindings && pass.name == name &&
                    pass.kind == rg::PassKind::Compute && pass.accesses.size() == bindings &&
                    std::ranges::count(snapshot.graph.passes, name, &rg::PlannedPass::name) == 1 &&
                    std::ranges::count(snapshot.run.commands, name, &rg::RecordedCommand::name) ==
                        1 &&
                    std::ranges::count(snapshot.run.commands, command.pass,
                                       &rg::RecordedCommand::pass) == 1,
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
            return write.output == rg::VersionId{write.input.resource, write.input.version + 1} &&
                   read.input == write.output && read.ranges.size() == 1 &&
                   read.ranges == write.ranges && read.sources.size() == 1 &&
                   read.sources[0].producer == producer && !read.sources[0].importedRevision &&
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
            const auto last = consumer.value_or(snapshot.run.passes.size());
            Require(producer < last && (!consumer || last < snapshot.run.passes.size()),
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
                const auto before = *barrier.beforePass;
                return before < snapshot.run.passes.size() && producer < before && before <= last;
            };
            if (!std::ranges::any_of(snapshot.run.barriers, covers))
            {
                throw WorkBarrierFailure(
                    snapshot, {access.input.resource, producer, consumer, source, destination});
            }
        }

        void CheckDependency(const SceneGraphDiagnostics& snapshot, Output source,
                             const rg::PlannedAccess& read, rg::PassIndex consumer,
                             rhi::AccessScope destination)
        {
            if (!Follows(read, source.access, source.pass))
            {
                throw WorkBarrierFailure(
                    snapshot,
                    {source.access.input.resource, source.pass, consumer, kComputeUav, destination},
                    WorkBarrierFailure::Kind::WrongContent);
            }
            CheckBarrier(snapshot, read, source.pass, consumer, kComputeUav, destination);
        }

        const rhi::BufferDesc& Buffer(const rg::GraphSnapshot& graph,
                                      const rg::PlannedAccess& access)
        {
            const auto& resource = graph.resources.at(access.input.resource);
            const auto& desc = std::get<rhi::BufferDesc>(resource.spec);
            Require(access.ranges.size() == 1 &&
                        std::get<rhi::BufferRange>(access.ranges.front()) ==
                            rhi::BufferRange{0, desc.sizeBytes},
                    "Work must bind the full physical buffer");
            return desc;
        }

        void CheckClear(const rg::GraphSnapshot& graph, const rg::PlannedAccess& clear,
                        uint64_t bytes)
        {
            const auto& desc = Buffer(graph, clear);
            Require(desc.sizeBytes == bytes && desc.memoryUsage == rhi::MemoryUsage::GpuOnly &&
                        (desc.usage & rhi::BufferUsage::ShaderReadWrite) ==
                            rhi::BufferUsage::ShaderReadWrite &&
                        clear.coverage == rg::WriteCoverage::FullOverwrite &&
                        clear.mode == rg::AccessMode::Write && clear.use == kUav,
                    "Work initialization must define the entire UAV");
        }

        void CheckUpdate(const SceneGraphDiagnostics& snapshot, Output initial,
                         const rg::PlannedAccess& update, rg::PassIndex pass)
        {
            Require(update.mode == rg::AccessMode::ReadWrite && update.use == kUav,
                    "Work update did not preserve the previous contents");
            CheckDependency(snapshot, initial, update, pass, kComputeUav);
        }

        void CheckRead(const SceneGraphDiagnostics& snapshot, Output source,
                       const rg::PlannedAccess& read, rg::PassIndex pass)
        {
            const auto& desc = Buffer(snapshot.graph, read);
            Require(read.mode == rg::AccessMode::Read && read.use == kSrv && !read.output &&
                        (desc.usage & rhi::BufferUsage::ShaderRead) == rhi::BufferUsage::ShaderRead,
                    "Work reader must bind a compute SRV");
            CheckDependency(snapshot, source, read, pass, kComputeRead);
        }

        bool SameContents(const rg::PlannedAccess& a, const rg::PlannedAccess& b)
        {
            return a.input == b.input && a.ranges == b.ranges &&
                   std::ranges::equal(a.sources, b.sources,
                                      [](const rg::ContentSource& x, const rg::ContentSource& y)
                                      {
                                          return x.version == y.version && x.range == y.range &&
                                                 x.producer == y.producer &&
                                                 x.importedRevision == y.importedRevision;
                                      });
        }

        const rg::PlannedAccess& Access(const rg::GraphSnapshot& graph, rg::PassIndex pass,
                                        std::string_view name)
        {
            const auto& accesses = graph.passes.at(pass).accesses;
            const auto matches = [&](const auto& access)
            { return graph.resources.at(access.input.resource).name == name; };
            Require(std::ranges::count_if(accesses, matches) == 1,
                    "Missing or duplicate resource in a work pass");
            return *std::ranges::find_if(accesses, matches);
        }

        void CheckSharedView(const rg::GraphSnapshot& graph, rg::PassIndex reference,
                             rg::PassIndex other)
        {
            for (const auto name : kViewResources)
            {
                const auto& expected = Access(graph, reference, name);
                const auto& input = Access(graph, other, name);
                Require(SameContents(expected, input) && input.use == expected.use &&
                            input.mode == rg::AccessMode::Read && !input.output,
                        "Work dispatches must read the same frozen view and scattered tables");
            }
        }

        void CheckRasterInput(const SceneGraphDiagnostics& snapshot, const rg::PlannedAccess& input)
        {
            const auto& draw = Command(snapshot, "Draw geometry section");
            const auto& raster = snapshot.graph.passes.at(draw.pass);
            const auto& reads = raster.accesses;
            const auto match = std::ranges::find(reads, input.input, &rg::PlannedAccess::input);
            Require(raster.kind == rg::PassKind::Graphics && match != reads.end() &&
                        match->mode == rg::AccessMode::Read &&
                        match->use.usage == input.use.usage &&
                        (match->use.stages & rhi::PipelineStage::VertexShader) ==
                            rhi::PipelineStage::VertexShader &&
                        SameContents(input, *match),
                    "Draw and work did not read the same scene input");
            const auto index = static_cast<size_t>(match - reads.begin());
            for (const auto& command : snapshot.run.commands)
            {
                if (command.name == draw.name)
                {
                    Require(command.pass == draw.pass &&
                                std::holds_alternative<rhi::DrawArguments>(command.arguments) &&
                                std::ranges::count(command.accesses, index) == 1,
                            "Direct draw did not bind the shared scene input");
                }
            }
        }

        void CheckInputs(const SceneGraphDiagnostics& snapshot, const ScenePublishReceipt& receipt,
                         const rg::RecordedCommand& command, uint64_t draws)
        {
            const auto& inputs = snapshot.graph.passes.at(command.pass).accesses;
            Require(inputs.size() >= kViewInputs &&
                        static_cast<uint64_t>(
                            std::ranges::count(snapshot.run.commands, "Draw geometry section",
                                               &rg::RecordedCommand::name)) == draws,
                    "Unexpected scene input or direct draw count");
            for (size_t i = 0; i < kViewInputs; ++i)
            {
                const auto& input = Access(snapshot.graph, command.pass, kViewResources[i]);
                const auto usage = i ? rg::Usage::ShaderResource : rg::Usage::ConstantBuffer;
                Require(input.use == rg::AccessUse{usage, kComputeRead.stage} &&
                            input.mode == rg::AccessMode::Read && !input.output &&
                            input.sources.size() == 1 &&
                            input.sources.front().version == input.input.version &&
                            input.sources.front().range == input.ranges.at(0),
                        "Generation did not bind the frozen root and every scene table");
                Buffer(snapshot.graph, input);
                if (i && receipt.uploadCounts[i - 1])
                {
                    Require(input.input.version > 0 && input.sources.front().producer &&
                                snapshot.graph.passes.at(*input.sources.front().producer)
                                    .name.starts_with("Scatter scene table"),
                            "Generation did not read the scattered table");
                }
                if (draws)
                {
                    CheckRasterInput(snapshot, input);
                }
            }
        }

        void CheckSceneReads(const SceneGraphDiagnostics& snapshot, rg::PassIndex consume,
                             bool uploaded)
        {
            const auto& graph = snapshot.graph;
            const auto& geometry = Access(graph, consume, "Scene geometry");
            Require(geometry.mode == rg::AccessMode::Read && geometry.use == kSrv &&
                        !geometry.output && (geometry.input.version != 0) == uploaded,
                    "Consumption did not read the current geometry storage");
            CheckRasterInput(snapshot, geometry);
            // Geometry may include untouched intervals from the clear or a prior submission.
            // Its final version, like each table, is exported for both shader stages.
            for (size_t i = 1; i <= kViewInputs; ++i)
            {
                const bool storage = i == kViewInputs;
                const auto& read = storage ? geometry : Access(graph, consume, kViewResources[i]);
                const auto& resource = graph.resources.at(read.input.resource);
                const auto& desc = Buffer(graph, read);
                constexpr auto stages = rhi::PipelineStage::VertexShader | kComputeRead.stage;
                Require(resource.origin == rg::ResourceOrigin::Imported &&
                            (desc.usage & rhi::BufferUsage::ShaderRead) ==
                                rhi::BufferUsage::ShaderRead &&
                            std::ranges::any_of(
                                graph.exports,
                                [&](const auto& out)
                                {
                                    return out.mode == rg::AccessMode::Read &&
                                           out.use ==
                                               rg::AccessUse{rg::Usage::ShaderResource, stages} &&
                                           SameContents(read, out);
                                }),
                        "Consumer lost the final shared scene range or version");
                if (!read.input.version)
                {
                    Require(!resource.initial.ranges.empty() &&
                                std::ranges::all_of(
                                    resource.initial.ranges,
                                    [](const auto& range)
                                    {
                                        return range.contentRevision && range.gpu &&
                                               std::ranges::any_of(
                                                   range.gpu->visible, [](auto scope)
                                                   { return Covers(scope, kComputeRead); });
                                    }),
                            "Imported scene data was not visible to compute");
                    continue;
                }
                const auto latest = std::ranges::find(read.sources, read.input.version,
                                                      &rg::ContentSource::version);
                Require(
                    latest != read.sources.end() && latest->producer &&
                        (!storage || graph.passes.at(*latest->producer).name == "Upload geometry"),
                    "Missing writer of the final scene version");
                CheckBarrier(snapshot, read, *latest->producer, consume,
                             storage ? kCopyWrite : kComputeUav, kComputeRead);
            }
        }

        struct Consumption
        {
            Output diagnostics;
            std::optional<Output> checks;
            std::optional<Output> loads;
        };

        Consumption CheckConsumption(const SceneGraphDiagnostics& snapshot,
                                     const SceneRasterStats& raster, const CompactOptions& options,
                                     uint32_t capacity, rg::PassIndex append, rg::PassIndex finish,
                                     bool readback)
        {
            const auto& graph = snapshot.graph;
            const Output diagnostics{append, Access(graph, append, "Work diagnostics")};
            const bool checks = options.consume && capacity;
            const bool trace = checks && options.traceLoads;
            const auto expect = [&](std::string_view name, bool present)
            {
                Require(std::ranges::count(graph.resources, name, &rg::PlannedResource::name) ==
                            (present ? 1 : 0),
                        "Unexpected work consumption storage");
            };
            expect("Work checks", checks);
            expect("Work checks readback", readback && checks);
            expect("Work item data", trace);
            expect("Work item data readback", readback && trace);
            Require((checks || Absent(snapshot, "Clear work checks")) &&
                        ((checks && readback) || Absent(snapshot, "Copy work checks")) &&
                        ((trace && readback) || Absent(snapshot, "Copy work item data")) &&
                        ((checks && raster.draws) || Absent(snapshot, "Consume work")),
                    "Unexpected work consumption pass");
            if (!checks)
            {
                return {diagnostics};
            }

            const auto groups = Groups(capacity);
            const auto clear = Dispatch(snapshot, "Clear work checks", groups, trace ? 2 : 1).pass;
            const auto& cleared = Access(graph, clear, "Work checks");
            CheckClear(graph, cleared, kCheckBytes * (uint64_t{capacity} + trace));
            std::optional<Output> loads;
            if (trace)
            {
                const auto& data = Access(graph, clear, "Work item data");
                CheckClear(graph, data, kLoadBytes * capacity);
                loads.emplace(clear, data);
            }
            if (!raster.draws)
            {
                return {diagnostics, Output{clear, cleared}, loads};
            }

            // Geometry, list, bucket, checks, diagnostics and optional per-item evidence.
            constexpr size_t kConsumerBindings = kViewInputs + 5;
            const auto consume =
                Dispatch(snapshot, "Consume work", groups, kConsumerBindings + trace).pass;
            CheckSharedView(graph, append, consume);
            CheckSceneReads(snapshot, consume, raster.geometryUploads != 0);
            const auto& geometry = Access(graph, consume, "Scene geometry");
            const auto name = options.retained ? "Imported compact work" : "Compact work";
            const auto& list = Access(graph, consume, name);
            const auto& bucket = Access(graph, consume, "Work bucket");
            const auto& updated = Access(graph, consume, "Work checks");
            const auto& final = Access(graph, consume, "Work diagnostics");
            CheckRead(snapshot, {append, Access(graph, append, name)}, list, consume);
            CheckRead(snapshot, {finish, Access(graph, finish, "Work bucket")}, bucket, consume);
            CheckUpdate(snapshot, {clear, cleared}, updated, consume);
            CheckUpdate(snapshot, diagnostics, final, consume);
            if (trace)
            {
                const auto& data = Access(graph, consume, "Work item data");
                CheckUpdate(snapshot, *loads, data, consume);
                loads.emplace(consume, data);
            }
            std::cout << "Consume graph: clear/consume=" << clear << '/' << consume
                      << " groups=" << groups << " geometry=" << geometry.input.resource << ':'
                      << geometry.input.version << " list=" << list.input.resource << ':'
                      << list.input.version << " bucket=" << bucket.input.resource << ':'
                      << bucket.input.version << " checks=" << updated.input.resource << ':'
                      << updated.input.version << "->" << updated.output.value().version
                      << " diagnostics=" << final.input.resource << ':' << final.input.version
                      << "->" << final.output.value().version << " trace=" << trace << '\n';
            return {{consume, final}, Output{consume, updated}, loads};
        }

        void CheckCopy(const SceneGraphDiagnostics& snapshot, std::string_view name, Output source,
                       uint64_t bytes)
        {
            const auto& graph = snapshot.graph;
            const auto it = std::ranges::find(graph.passes, name, &rg::PlannedPass::name);
            Require(it != graph.passes.end() && it->kind == rg::PassKind::Copy &&
                        it->accesses.size() == 2 &&
                        std::ranges::count(graph.passes, name, &rg::PlannedPass::name) == 1,
                    "Missing or duplicate work copy pass");
            const auto pass = static_cast<rg::PassIndex>(it - graph.passes.begin());
            const auto readIt =
                std::ranges::find(it->accesses, rg::AccessMode::Read, &rg::PlannedAccess::mode);
            const auto writeIt =
                std::ranges::find(it->accesses, rg::AccessMode::Write, &rg::PlannedAccess::mode);
            Require(readIt != it->accesses.end() && writeIt != it->accesses.end(),
                    "Missing copy source or destination");
            const auto& read = *readIt;
            const auto& write = *writeIt;
            CheckDependency(snapshot, source, read, pass, kCopyRead);
            const auto& input = Buffer(graph, read);
            const auto& target = Buffer(graph, write);
            Require(
                input.sizeBytes == bytes && target.sizeBytes == bytes &&
                    (input.usage & rhi::BufferUsage::CopySource) == rhi::BufferUsage::CopySource &&
                    target.memoryUsage == rhi::MemoryUsage::Readback &&
                    read.mode == rg::AccessMode::Read && !read.output &&
                    read.use == rg::AccessUse{rg::Usage::CopySource} &&
                    write.mode == rg::AccessMode::Write &&
                    write.coverage == rg::WriteCoverage::FullOverwrite &&
                    write.use == rg::AccessUse{rg::Usage::CopyDestination} &&
                    std::ranges::count_if(graph.exports,
                                          [&](const auto& host)
                                          {
                                              return host.mode == rg::AccessMode::Read &&
                                                     Follows(host, write, pass) &&
                                                     host.use == rg::AccessUse{rg::Usage::HostRead};
                                          }) == 1,
                "Readback did not copy and export the final work range");
            CheckBarrier(snapshot, write, pass, {}, kCopyWrite, kHostRead);
        }

        void CheckCompactGraph(const SceneGraphDiagnostics& snapshot,
                               const rg::RecordedCommand* build, uint32_t instances, uint32_t maps,
                               const CompactOptions& options, const SceneRasterStats& raster,
                               bool readback)
        {
            const auto& graph = snapshot.graph;
            const auto logical = options.capacity.value_or(maps);
            const auto copied = logical + (options.guard ? 1u : 0u);
            const auto entries = std::max(1u, copied);
            const auto groups =
                options.preserve ? 1u : Groups(std::max(entries, options.record ? instances : 0u));
            const auto clear = Dispatch(snapshot, "Clear compact work", groups,
                                        options.preserve ? 2
                                        : options.record ? 4
                                                         : 3)
                                   .pass;
            const auto append = Dispatch(snapshot, "Append work", Groups(instances),
                                         kViewInputs + 3 + options.record)
                                    .pass;
            const auto finish = Dispatch(snapshot, "Finalize work", 1, 2).pass;
            if (build)
            {
                CheckSharedView(graph, build->pass, append);
            }
            const auto listName = options.retained ? "Imported compact work" : "Compact work";
            const auto& list = Access(graph, append, listName);
            Require(list.mode == rg::AccessMode::ReadWrite && list.use == kUav &&
                        Buffer(graph, list).sizeBytes == kItemBytes * entries &&
                        (!options.preserve ||
                         (list.sources.size() == 1 && list.sources[0].importedRevision &&
                          list.sources[0].range == list.ranges.front())),
                    "Append must cover the physical list and preserve imported contents");
            const auto checkOutput = [&](std::string_view name, uint64_t bytes)
            {
                const auto& initial = Access(graph, clear, name);
                CheckClear(graph, initial, bytes);
                CheckUpdate(snapshot, {clear, initial}, Access(graph, append, name), append);
            };
            if (!options.preserve)
            {
                checkOutput(listName, kItemBytes * entries);
            }
            checkOutput("Work counts", kMetadataBytes);
            checkOutput("Work diagnostics", kMetadataBytes);
            if (options.record)
            {
                checkOutput("Work instance data", kReservationBytes * instances);
            }
            const auto& counts = Access(graph, append, "Work counts");
            const auto& readCounts = Access(graph, finish, "Work counts");
            const auto& bucket = Access(graph, finish, "Work bucket");
            CheckRead(snapshot, {append, counts}, readCounts, finish);
            CheckClear(graph, bucket, kMetadataBytes);
            const auto final =
                CheckConsumption(snapshot, raster, options, logical, append, finish, readback);

            const auto hosts =
                std::ranges::count_if(graph.exports, [](const auto& access)
                                      { return access.use.usage == rg::Usage::HostRead; });
            const auto probes =
                std::ranges::count(graph.passes, "Copy scene probe result", &rg::PlannedPass::name);
            const auto copies = !readback ? 0
                                : !build  ? 3
                                          : 4 + (copied != 0) + options.record +
                                                final.checks.has_value() + final.loads.has_value();
            Require(hosts == probes + copies, "Unexpected work readback count");
            if (!build)
            {
                Require(Absent(snapshot, "Clear fixed work") &&
                            Absent(snapshot, "Build fixed work") &&
                            Absent(snapshot, "Copy fixed work") &&
                            Absent(snapshot, "Copy compact work") &&
                            Absent(snapshot, "Copy work instance data"),
                        "Unexpected statistics work or observation");
            }
            if (!readback)
            {
                for (auto name :
                     {"Copy fixed work", "Copy compact work", "Copy work counts",
                      "Copy work bucket", "Copy work diagnostics", "Copy work instance data",
                      "Copy work checks", "Copy work item data"})
                {
                    Require(Absent(snapshot, name), "Unobserved work must not be copied");
                }
                std::cout << "Work graph: BudgetFull copies=0\n";
                return;
            }
            uint64_t bytes = 0;
            const auto copy = [&](std::string_view name, Output source, uint64_t size)
            {
                CheckCopy(snapshot, name, source, size);
                bytes += size;
            };
            if (build)
            {
                copy("Copy fixed work",
                     {build->pass, Access(graph, build->pass, "Fixed geometry work")},
                     kItemBytes * maps);
            }
            if (build && copied)
            {
                copy("Copy compact work", {append, list}, kItemBytes * copied);
            }
            else
            {
                Require(Absent(snapshot, "Copy compact work"), "A dummy item was copied");
            }
            if (options.record)
            {
                copy("Copy work instance data",
                     {append, Access(graph, append, "Work instance data")},
                     kReservationBytes * instances);
            }
            else
            {
                Require(Absent(snapshot, "Copy work instance data"),
                        "Ordinary work copied reservation data");
            }
            copy("Copy work counts", {append, counts}, kMetadataBytes);
            copy("Copy work diagnostics", final.diagnostics, kMetadataBytes);
            copy("Copy work bucket", {finish, bucket}, kMetadataBytes);
            if (final.checks)
            {
                copy("Copy work checks", *final.checks,
                     kCheckBytes * (uint64_t{logical} + options.traceLoads));
            }
            if (final.loads)
            {
                copy("Copy work item data", *final.loads, kLoadBytes * logical);
            }
            std::cout << (build ? "Work graph: " : "Statistics graph: ")
                      << "clear/append/finalize passes=" << clear << '/' << append << '/' << finish
                      << " groups=" << groups << '/' << Groups(instances)
                      << "/1 counts=" << readCounts.input.resource << ':'
                      << readCounts.input.version << " I/M/C=" << instances << '/' << maps << '/'
                      << logical << " listBytes=" << kItemBytes * entries
                      << " preserve=" << options.preserve << " guard=" << options.guard
                      << " record=" << options.record << " hostCopies=" << copies
                      << " bytes=" << bytes << '\n';
        }
    }

    void CheckStatisticsGraph(const SceneViewReceipt& frame, uint32_t instances, uint32_t maps,
                              uint32_t capacity)
    {
        const auto& snapshot = Snapshot(frame.publication);
        CheckInputs(snapshot, frame.publication, Command(snapshot, "Append work"),
                    frame.raster.draws);
        CheckCompactGraph(snapshot, nullptr, instances, maps, {.capacity = capacity}, frame.raster,
                          frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted);
    }

    namespace
    {
        const rg::RecordedCommand& CheckFixed(const SceneGraphDiagnostics& snapshot,
                                              const ScenePublishReceipt& publication,
                                              uint32_t instances, uint32_t maps, uint64_t draws)
        {
            const auto& build =
                Dispatch(snapshot, "Build fixed work", Groups(instances), kViewInputs + 1);
            const auto clear = Dispatch(snapshot, "Clear fixed work", Groups(maps), 1).pass;
            const auto& init = snapshot.graph.passes.at(clear).accesses.front();
            const auto& output = Access(snapshot.graph, build.pass, "Fixed geometry work");
            CheckClear(snapshot.graph, init, kItemBytes * maps);
            CheckUpdate(snapshot, {clear, init}, output, build.pass);
            CheckInputs(snapshot, publication, build, draws);
            return build;
        }
    }

    void CheckDetailedGraph(const SceneViewReceipt& frame, uint32_t instances, uint32_t maps,
                            uint32_t capacity)
    {
        const auto& snapshot = Snapshot(frame.publication);
        const auto& build =
            CheckFixed(snapshot, frame.publication, instances, maps, frame.raster.draws);
        CheckCompactGraph(snapshot, &build, instances, maps,
                          {.capacity = capacity, .consume = true}, frame.raster,
                          frame.geometryWorkStatus == GeometryWorkObservationStatus::Submitted);
    }

    void CheckWorkGraph(const FixedWorkSubmission& frame)
    {
        const auto& snapshot = Snapshot(frame.publication);
        const auto& build = CheckFixed(snapshot, frame.publication, frame.instances, frame.maps,
                                       frame.raster.draws);
        if (ComparesCompact(frame.mode))
        {
            CheckCompactGraph(snapshot, &build, frame.instances, frame.maps, frame.options,
                              frame.raster, true);
        }
        else
        {
            Require(Absent(snapshot, "Append work") && Absent(snapshot, "Consume work") &&
                        Absent(snapshot, "Clear work checks"),
                    "Unexpected compact dispatch");
            const auto& output = Access(snapshot.graph, build.pass, "Fixed geometry work");
            CheckCopy(snapshot, "Copy fixed work", {build.pass, output}, kItemBytes * frame.maps);
        }
    }
}
