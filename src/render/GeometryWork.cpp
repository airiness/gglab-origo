#include "GeometryWork.h"

#include <origo/core/Bytes.h>

namespace origo::render::detail
{
    namespace rg = rendergraph;

    namespace
    {
        constexpr auto kCompute = rhi::PipelineStage::ComputeShader;
        constexpr rg::AccessUse kUav{rg::Usage::StructuredUav, kCompute};
        constexpr auto kFull = rg::WriteCoverage::FullOverwrite;
        constexpr auto kStorage = rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::CopySource;
        constexpr auto kOutput = rhi::DescriptorKind::StructuredBufferUav;

        struct CompactOutputs
        {
            rg::BufferVersion list;
            rg::BufferVersion counts;
            rg::BufferVersion bucket;
            rg::BufferVersion diagnostics;
        };

        CompactOutputs AddCompactPasses(rg::Graph& graph, ScenePasses& passes,
                                        const PreparedSceneView& view, const GeometryWorkPlan& plan,
                                        CompactWorkPrograms programs, bool frustumCulling)
        {
            const rhi::BufferRange listRange{0, plan.listBytes};
            const rhi::BufferRange countsRange{0, plan.countsBytes};
            const rhi::BufferRange diagnosticsRange{0, plan.diagnosticsBytes};
            const rhi::BufferRange bucketRange{0, plan.bucketBytes};
            const auto reset = graph.AddPass("Clear compact work", rg::PassKind::Compute);
            const auto initialize =
                [&](const char* name, rhi::BufferRange range, rhi::BufferUsage usage)
            {
                const auto storage =
                    graph.CreateBuffer(name, {range.sizeBytes, rhi::MemoryUsage::GpuOnly, usage});
                return graph.Write(reset, storage, kUav, range, kFull);
            };
            const auto empty = initialize("Compact work", listRange, kStorage);
            const auto zero =
                initialize("Work counts", countsRange, kStorage | rhi::BufferUsage::ShaderRead);
            const auto cleared = initialize("Work diagnostics", diagnosticsRange, kStorage);
            using Clear = SceneAbi::ClearCompactIndices;
            const std::array clearViews{
                rg::ViewBinding{empty.token, kOutput, offsetof(Clear, items), listRange,
                                sizeof(SceneAbi::WorkItem)},
                rg::ViewBinding{zero.token, kOutput, offsetof(Clear, counts), countsRange,
                                sizeof(SceneAbi::WorkCounts)},
                rg::ViewBinding{cleared.token, kOutput, offsetof(Clear, diagnostics),
                                diagnosticsRange, sizeof(SceneAbi::WorkDiagnostics)}};
            passes.Add(clearViews.size(),
                       {reset, rg::ComputeCallback{
                                   [pipeline = programs.clear, capacity = plan.capacity,
                                    clearViews](rg::ComputeContext& context)
                                   {
                                       const Clear push{.capacity = capacity};
                                       static_cast<void>(context.Dispatch(
                                           pipeline, {PlanSceneDispatch(capacity).groupsX, 1, 1},
                                           {.push = core::Bytes(push), .views = clearViews},
                                           "Clear compact work"));
                                   }}});

            const auto append = graph.AddPass("Append work", rg::PassKind::Compute);
            const auto command = view.Read(graph, append, kCompute, kCompute);
            const auto list = graph.ReadWrite(append, empty.version, kUav, listRange);
            const auto counts = graph.ReadWrite(append, zero.version, kUav, countsRange);
            const auto diagnostics =
                graph.ReadWrite(append, cleared.version, kUav, diagnosticsRange);
            using Append = SceneAbi::AppendWorkIndices;
            const std::array appendViews{
                rg::ViewBinding{list.token, kOutput, offsetof(Append, items), listRange,
                                sizeof(SceneAbi::WorkItem)},
                rg::ViewBinding{counts.token, kOutput, offsetof(Append, counts), countsRange,
                                sizeof(SceneAbi::WorkCounts)},
                rg::ViewBinding{diagnostics.token, kOutput, offsetof(Append, diagnostics),
                                diagnosticsRange, sizeof(SceneAbi::WorkDiagnostics)}};
            passes.Add(appendViews.size(),
                       {append, rg::ComputeCallback{
                                    [pipeline = programs.append, command,
                                     groups = PlanSceneDispatch(plan.instances).groupsX,
                                     frustumCulling, appendViews](rg::ComputeContext& context)
                                    {
                                        const Append push{.frustumCulling =
                                                              frustumCulling ? 1u : 0u};
                                        static_cast<void>(command.Dispatch(
                                            context, pipeline, {groups, 1, 1}, core::Bytes(push),
                                            appendViews, "Append work"));
                                    }}});

            // The reservation count alone is not a completion signal for list writes.
            const auto finish = graph.AddPass("Finalize work", rg::PassKind::Compute);
            const auto raw = graph.Read(finish, counts.version,
                                        {rg::Usage::ShaderResource, kCompute}, countsRange);
            const auto storage = graph.CreateBuffer(
                "Work bucket", {plan.bucketBytes, rhi::MemoryUsage::GpuOnly, kStorage});
            const auto bucket = graph.Write(finish, storage, kUav, bucketRange, kFull);
            using Finalize = SceneAbi::FinalizeWorkIndices;
            const std::array finalViews{
                rg::ViewBinding{raw, rhi::DescriptorKind::StructuredBufferSrv,
                                offsetof(Finalize, counts), countsRange,
                                sizeof(SceneAbi::WorkCounts)},
                rg::ViewBinding{bucket.token, kOutput, offsetof(Finalize, bucket), bucketRange,
                                sizeof(SceneAbi::WorkBucket)}};
            passes.Add(finalViews.size(),
                       {finish, rg::ComputeCallback{
                                    [pipeline = programs.finalize, capacity = plan.capacity,
                                     finalViews](rg::ComputeContext& context)
                                    {
                                        const Finalize push{.capacity = capacity};
                                        static_cast<void>(context.Dispatch(
                                            pipeline, {1, 1, 1},
                                            {.push = core::Bytes(push), .views = finalViews},
                                            "Finalize work"));
                                    }}});
            return {list.version, counts.version, bucket.version, diagnostics.version};
        }
    }

    std::optional<rhi::RhiError>
    GeometryWork::AddPasses(rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
                            ScenePasses& passes, SceneReadbackCopies& copies, rhi::Device& device,
                            const PreparedSceneView& view) const
    {
        const auto reference =
            fixed.AddPasses(graph, passes, view, plan.fixedBytes, frustumCulling);
        std::optional<CompactOutputs> outputs;
        if (compact)
        {
            outputs = AddCompactPasses(graph, passes, view, plan, *compact, frustumCulling);
        }
        if (!readback)
        {
            return {};
        }

        auto& work = copies.destinations.work;
        const auto copy = [&](std::optional<SceneReadback>& destination, rg::BufferVersion version,
                              uint64_t bytes, const char* name,
                              const char* pass) -> std::optional<rhi::RhiError>
        {
            auto target = copies.Add(graph, imports, passes, device, version, bytes, name, pass);
            if (auto* error = std::get_if<rhi::RhiError>(&target))
            {
                return std::move(*error);
            }
            destination.emplace(std::get<SceneReadback>(std::move(target)));
            return {};
        };
        if (auto error = copy(work.fixed, reference, plan.fixedBytes, "Fixed work readback",
                              "Copy fixed work"))
        {
            return error;
        }
        if (!outputs)
        {
            return {};
        }
        if (auto error = copy(work.list, outputs->list, plan.listBytes, "Compact work readback",
                              "Copy compact work"))
        {
            return error;
        }
        if (auto error = copy(work.counts, outputs->counts, plan.countsBytes,
                              "Work counts readback", "Copy work counts"))
        {
            return error;
        }
        if (auto error = copy(work.bucket, outputs->bucket, plan.bucketBytes,
                              "Work bucket readback", "Copy work bucket"))
        {
            return error;
        }
        return copy(work.diagnostics, outputs->diagnostics, plan.diagnosticsBytes,
                    "Work diagnostics readback", "Copy work diagnostics");
    }
}
