#include "GeometryWork.h"

#include <origo/core/Bytes.h>
#include <origo/core/DevAssert.h>

#include <algorithm>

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
        constexpr uint32_t kStride = sizeof(SceneAbi::WorkItem);
        static_assert(sizeof(SceneAbi::WorkCounts) == kStride &&
                      sizeof(SceneAbi::WorkDiagnostics) == kStride);

        struct CompactBuffers
        {
            rg::BufferVersion list;
            rg::BufferVersion counts;
            rg::BufferVersion diagnostics;
            std::optional<rg::BufferVersion> instanceData;
        };

        CompactBuffers ClearCompact(rg::Graph& graph, ScenePasses& passes,
                                    std::vector<rg::ImportBinding>& imports,
                                    const CompactGeometryWork& programs,
                                    const GeometryWorkPlan& plan)
        {
            using Clear = SceneAbi::ClearCompactIndices;
            const auto pass = graph.AddPass("Clear compact work", rg::PassKind::Compute);
            std::vector<rg::ViewBinding> views;
            const auto initialize = [&](rg::BufferVersion input, uint64_t bytes, uint32_t offset,
                                        uint32_t stride = kStride)
            {
                const rhi::BufferRange range{0, bytes};
                const auto write = graph.Write(pass, input, kUav, range, kFull);
                views.push_back({write.token, kOutput, offset, range, stride});
                return write.version;
            };
            const auto storage =
                [&](const char* name, uint64_t bytes, rhi::BufferUsage usage = kStorage)
            { return graph.CreateBuffer(name, {bytes, rhi::MemoryUsage::GpuOnly, usage}); };
            auto list = [&]
            {
                if (!programs.list)
                {
                    auto usage = plan.listCopyBytes ? kStorage : rhi::BufferUsage::ShaderReadWrite;
                    if (plan.checkBytes)
                    {
                        usage = usage | rhi::BufferUsage::ShaderRead;
                    }
                    return storage("Compact work", plan.listBytes, usage);
                }
                const auto& input = *programs.list;
                auto version = graph.ImportBuffer("Imported compact work", input.handle, input.desc,
                                                  input.state->GetSnapshot());
                rg::AddImportBinding(imports, {version.GetResourceIndex(), *input.state});
                return version;
            }();
            const bool clearList = !programs.list || programs.list->initialize;
            if (clearList)
            {
                list = initialize(list, plan.listBytes, offsetof(Clear, items));
            }
            const auto counts = initialize(
                storage("Work counts", plan.countsBytes, kStorage | rhi::BufferUsage::ShaderRead),
                plan.countsBytes, offsetof(Clear, counts));
            const auto diagnostics =
                initialize(storage("Work diagnostics", plan.diagnosticsBytes),
                           plan.diagnosticsBytes, offsetof(Clear, diagnostics));
            const auto& inspection = programs.inspection;
            std::optional<rg::BufferVersion> instanceData;
            if (plan.instanceDataBytes)
            {
                instanceData = initialize(storage("Work instance data", plan.instanceDataBytes),
                                          plan.instanceDataBytes, offsetof(Clear, instanceData),
                                          plan.inspection.instanceStrideBytes);
            }
            const auto entries = clearList ? plan.listEntries : 0u;
            const auto slots = instanceData ? plan.instances : 0u;
            const auto groups = PlanSceneDispatch(std::max({1u, entries, slots})).groupsX;
            passes.Add(views.size(),
                       {pass, rg::ComputeCallback{
                                  [pipeline = programs.clear, groups, entries, slots,
                                   parameter = inspection ? inspection->clearParameter : 0u,
                                   views](rg::ComputeContext& context)
                                  {
                                      const Clear push{.capacity = entries,
                                                       .instanceCapacity = slots,
                                                       .inspectionParameter = parameter};
                                      static_cast<void>(context.Dispatch(
                                          pipeline, {groups, 1, 1},
                                          {.push = core::Bytes(push), .views = views},
                                          "Clear compact work"));
                                  }}});
            return {list, counts, diagnostics, instanceData};
        }

        CompactBuffers AppendCompact(rg::Graph& graph, ScenePasses& passes,
                                     const PreparedSceneView& view, const GeometryWork& work,
                                     CompactBuffers buffers)
        {
            using Append = SceneAbi::AppendWorkIndices;
            const auto& plan = work.plan;
            const auto& programs = *work.compact;
            const auto& inspection = programs.inspection;
            const auto pass = graph.AddPass("Append work", rg::PassKind::Compute);
            const auto command = view.Read(graph, pass, kCompute, kCompute);
            std::vector<rg::ViewBinding> views;
            const auto update = [&](rg::BufferVersion& buffer, uint64_t bytes, uint32_t offset,
                                    uint32_t stride = kStride)
            {
                const rhi::BufferRange range{0, bytes};
                const auto write = graph.ReadWrite(pass, buffer, kUav, range);
                views.push_back({write.token, kOutput, offset, range, stride});
                buffer = write.version;
            };
            update(buffers.list, plan.listBytes, offsetof(Append, items));
            update(buffers.counts, plan.countsBytes, offsetof(Append, counts));
            update(buffers.diagnostics, plan.diagnosticsBytes, offsetof(Append, diagnostics));
            if (buffers.instanceData)
            {
                update(*buffers.instanceData, plan.instanceDataBytes,
                       offsetof(Append, instanceData), plan.inspection.instanceStrideBytes);
            }
            passes.Add(views.size(),
                       {pass, rg::ComputeCallback{
                                  [pipeline = programs.append, command,
                                   groups = PlanSceneDispatch(plan.instances).groupsX,
                                   frustum = work.request.frustumCulling, capacity = plan.capacity,
                                   parameter = inspection ? inspection->appendParameter : 0u,
                                   views](rg::ComputeContext& context)
                                  {
                                      const Append push{.frustumCulling = frustum ? 1u : 0u,
                                                        .capacity = capacity,
                                                        .inspectionParameter = parameter};
                                      static_cast<void>(command.Dispatch(
                                          context, pipeline, {groups, 1, 1}, core::Bytes(push),
                                          views, "Append work"));
                                  }}});
            return buffers;
        }

        // The reservation count alone is not a completion signal for list writes.
        CompactWorkBatch FinalizeCompact(rg::Graph& graph, ScenePasses& passes,
                                         const GeometryWork& work, const CompactBuffers& buffers)
        {
            const auto& plan = work.plan;
            const rhi::BufferRange countsRange{0, plan.countsBytes};
            const rhi::BufferRange bucketRange{0, plan.bucketBytes};
            const auto finish = graph.AddPass("Finalize work", rg::PassKind::Compute);
            const auto raw = graph.Read(finish, buffers.counts,
                                        {rg::Usage::ShaderResource, kCompute}, countsRange);
            const auto usage = plan.checkBytes ? kStorage | rhi::BufferUsage::ShaderRead : kStorage;
            const auto storage = graph.CreateBuffer(
                "Work bucket", {plan.bucketBytes, rhi::MemoryUsage::GpuOnly, usage});
            const auto bucket = graph.Write(finish, storage, kUav, bucketRange, kFull);
            using Finalize = SceneAbi::FinalizeWorkIndices;
            const std::array views{rg::ViewBinding{raw, rhi::DescriptorKind::StructuredBufferSrv,
                                                   offsetof(Finalize, counts), countsRange,
                                                   sizeof(SceneAbi::WorkCounts)},
                                   rg::ViewBinding{bucket.token, kOutput,
                                                   offsetof(Finalize, bucket), bucketRange,
                                                   sizeof(SceneAbi::WorkBucket)}};
            passes.Add(views.size(),
                       {finish, rg::ComputeCallback{
                                    [pipeline = work.compact->finalize, capacity = plan.capacity,
                                     views](rg::ComputeContext& context)
                                    {
                                        const Finalize push{.capacity = capacity};
                                        static_cast<void>(context.Dispatch(
                                            pipeline, {1, 1, 1},
                                            {.push = core::Bytes(push), .views = views},
                                            "Finalize work"));
                                    }}});
            return {plan, buffers.list, bucket.version, buffers.diagnostics};
        }
    }

    std::variant<GeometryWorkPlan, GeometryWorkError>
    GeometryWork::Plan(const SceneDesc& scene, const SceneStorageLimits& limits,
                       uint64_t maxBufferBytes) const
    {
        if (request.inspection != GeometryWorkInspection::Statistics)
        {
            return GeometryWorkError{"geometryWork", "inspection",
                                     static_cast<uint32_t>(request.inspection), 0};
        }
        const auto capacity = request.capacity.value_or(scene.materialMapCapacity);
        const auto inspection =
            compact && compact->inspection ? compact->inspection->layout : WorkInspectionLayout{};
        return PlanGeometryWork(scene, layout, capacity, limits, maxBufferBytes, inspection,
                                consumer ? consumer->inspection : ConsumptionInspectionLayout{});
    }

    std::optional<rhi::RhiError>
    GeometryWork::AddPasses(rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
                            ScenePasses& passes, SceneReadbackCopies& copies, rhi::Device& device,
                            const PreparedSceneView& view,
                            const std::optional<GeometrySource>& geometry) const
    {
        ORIGO_DEV_ASSERT(plan.GeneratesFixed() == fixed.has_value() &&
                         plan.GeneratesCompact() == compact.has_value() &&
                         plan.ConsumesCompact() == consumer.has_value());
        std::optional<rg::BufferVersion> reference;
        if (plan.GeneratesFixed())
        {
            reference =
                fixed->AddPasses(graph, passes, view, plan.fixedBytes, request.frustumCulling);
        }
        std::optional<CompactBuffers> outputs;
        std::optional<CompactWorkBatch> batch;
        std::optional<ConsumedWork> consumed;
        if (plan.GeneratesCompact())
        {
            auto cleared = ClearCompact(graph, passes, imports, *compact, plan);
            outputs = AppendCompact(graph, passes, view, *this, cleared);
            batch.emplace(FinalizeCompact(graph, passes, *this, *outputs));
            if (plan.checkBytes)
            {
                consumed = consumer->AddPasses(graph, passes, view, geometry, *batch);
            }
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
            if (!bytes)
            {
                return {};
            }
            auto target = copies.Add(graph, imports, passes, device, version, bytes, name, pass);
            if (auto* error = std::get_if<rhi::RhiError>(&target))
            {
                return std::move(*error);
            }
            destination.emplace(std::get<SceneReadback>(std::move(target)));
            return {};
        };
        if (reference)
        {
            if (auto error = copy(work.fixed, *reference, plan.fixedBytes, "Fixed work readback",
                                  "Copy fixed work"))
            {
                return error;
            }
        }
        if (!outputs)
        {
            return {};
        }
        if (auto error = copy(work.list, batch->list, plan.listCopyBytes, "Compact work readback",
                              "Copy compact work"))
        {
            return error;
        }
        if (auto error = copy(work.counts, outputs->counts, plan.countsBytes,
                              "Work counts readback", "Copy work counts"))
        {
            return error;
        }
        if (auto error = copy(work.bucket, batch->bucket, plan.bucketBytes, "Work bucket readback",
                              "Copy work bucket"))
        {
            return error;
        }
        const auto diagnostics = consumed ? consumed->diagnostics : batch->diagnostics;
        if (auto error = copy(work.diagnostics, diagnostics, plan.diagnosticsBytes,
                              "Work diagnostics readback", "Copy work diagnostics"))
        {
            return error;
        }
        work.inspection = compact->inspection;
        if (outputs->instanceData)
        {
            if (auto error = copy(work.instanceData, *outputs->instanceData, plan.instanceDataBytes,
                                  "Work instance data readback", "Copy work instance data"))
            {
                return error;
            }
        }
        if (plan.ConsumesCompact())
        {
            work.consumption = consumer->result;
        }
        if (consumed)
        {
            if (auto error = copy(work.checks, consumed->checks, plan.checkBytes,
                                  "Work checks readback", "Copy work checks"))
            {
                return error;
            }
            if (consumed->loads)
            {
                return copy(work.loads, *consumed->loads, plan.loadBytes, "Work loads readback",
                            "Copy work loads");
            }
        }
        return {};
    }
}
