#include "GeometryWork.h"
#include "WorkPush.h"

#include <SceneShaders/AppendWork.h>
#include <SceneShaders/FinalizeWork.h>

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
                    if (plan.checkBytes || plan.mesh)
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
            if (plan.clearList)
            {
                list = initialize(list, plan.listBytes, offsetof(Clear, items));
            }
            const auto counts = initialize(
                storage("Work counts", plan.countsBytes, kStorage | rhi::BufferUsage::ShaderRead),
                plan.countsBytes, offsetof(Clear, counts));
            const auto diagnostics =
                initialize(storage("Work diagnostics", plan.diagnosticsBytes),
                           plan.diagnosticsBytes, offsetof(Clear, diagnostics));
            std::optional<rg::BufferVersion> instanceData;
            if (plan.instanceDataBytes)
            {
                instanceData = initialize(
                    storage("Work instance data", plan.instanceDataBytes), plan.instanceDataBytes,
                    offsetof(WorkPush<Clear>, bindings), plan.inspection.instanceStrideBytes);
            }
            const auto entries = plan.clearList ? plan.listEntries : 0u;
            const auto slots = instanceData ? plan.instances : 0u;
            const auto groups = PlanWorkDispatch(std::max({1u, entries, slots})).groupsX;
            passes.Add(
                views.size(),
                {pass,
                 rg::ComputeCallback{
                     [kernel = programs.clear, groups, entries, views](rg::ComputeContext& context)
                     {
                         WorkPush<Clear> push{.indices = {.capacity = entries}};
                         static_cast<void>(context.Dispatch(
                             kernel.pipeline, {groups, 1, 1},
                             {.push = push.Bytes(kernel), .views = views}, "Clear compact work"));
                     }}});
            return {list, counts, diagnostics, instanceData};
        }

        CompactBuffers AppendCompact(rg::Graph& graph, ScenePasses& passes,
                                     const PreparedSceneView& view, const GeometryWork& work,
                                     CompactBuffers buffers, WorkCopySources& sources)
        {
            using Append = SceneAbi::AppendWorkIndices;
            const auto& plan = work.plan;
            const auto& programs = *work.programs.compact;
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
                return write.token;
            };
            update(buffers.list, plan.listBytes, offsetof(Append, items));
            sources.appendCounts =
                update(buffers.counts, plan.countsBytes, offsetof(Append, counts));
            update(buffers.diagnostics, plan.diagnosticsBytes, offsetof(Append, diagnostics));
            if (buffers.instanceData)
            {
                update(*buffers.instanceData, plan.instanceDataBytes,
                       offsetof(WorkPush<Append>, bindings), plan.inspection.instanceStrideBytes);
            }
            // Extended kernels own a different program and push layout.
            namespace program = shader::ids::SceneShaders::AppendWork;
            static constexpr std::array fields{
                rg::PushField{"counts", offsetof(Append, counts), rg::PushFieldKind::View},
                rg::PushField{"frustumCulling", offsetof(Append, frustumCulling),
                              rg::PushFieldKind::Uint32},
                rg::PushField{"capacity", offsetof(Append, capacity), rg::PushFieldKind::Uint32}};
            static constexpr rg::ShaderInputLayout layout{program::kProgramId,
                                                          program::kDefaultVariantId, fields};
            passes.Add(views.size(),
                       {pass, rg::ComputeCallback{
                                  [kernel = programs.append, command,
                                   groups = PlanWorkDispatch(plan.instances).groupsX,
                                   frustum = plan.request.frustumCulling, capacity = plan.capacity,
                                   views](rg::ComputeContext& context)
                                  {
                                      WorkPush<Append> push{
                                          .indices = {.frustumCulling = frustum ? 1u : 0u,
                                                      .capacity = capacity}};
                                      static_cast<void>(
                                          command.Dispatch(context, kernel.pipeline, {groups, 1, 1},
                                                           push.Bytes(kernel), views, "Append work",
                                                           kernel.bindings ? nullptr : &layout));
                                  }}});
            return buffers;
        }

        // The reservation count alone is not a completion signal for list writes.
        CompactWorkBatch FinalizeCompact(rg::Graph& graph, ScenePasses& passes,
                                         const GeometryWork& work, const CompactBuffers& buffers,
                                         WorkCopySources& sources)
        {
            const auto& plan = work.plan;
            const rhi::BufferRange countsRange{0, plan.countsBytes};
            const rhi::BufferRange bucketRange{0, plan.bucketBytes};
            const auto finish = graph.AddPass("Finalize work", rg::PassKind::Compute);
            const auto raw = graph.Read(finish, buffers.counts,
                                        {rg::Usage::ShaderResource, kCompute}, countsRange);
            const auto usage =
                plan.checkBytes || plan.mesh ? kStorage | rhi::BufferUsage::ShaderRead : kStorage;
            const auto storage = graph.CreateBuffer(
                "Work bucket", {plan.bucketBytes, rhi::MemoryUsage::GpuOnly, usage});
            const auto bucket = graph.Write(finish, storage, kUav, bucketRange, kFull);
            sources.countsInput.emplace(raw, rg::PassBoundary::Before, countsRange);
            sources.bucketOutput.emplace(bucket.token, rg::PassBoundary::After, bucketRange);
            using Finalize = SceneAbi::FinalizeWorkIndices;
            namespace program = shader::ids::SceneShaders::FinalizeWork;
            static constexpr std::array fields{
                rg::PushField{"counts", offsetof(Finalize, counts), rg::PushFieldKind::View},
                rg::PushField{"bucket", offsetof(Finalize, bucket), rg::PushFieldKind::View},
                rg::PushField{"capacity", offsetof(Finalize, capacity), rg::PushFieldKind::Uint32}};
            static constexpr rg::ShaderInputLayout layout{program::kProgramId,
                                                          program::kDefaultVariantId, fields};
            const std::array views{rg::ViewBinding{raw, rhi::DescriptorKind::StructuredBufferSrv,
                                                   offsetof(Finalize, counts), countsRange,
                                                   sizeof(SceneAbi::WorkCounts)},
                                   rg::ViewBinding{bucket.token, kOutput,
                                                   offsetof(Finalize, bucket), bucketRange,
                                                   sizeof(SceneAbi::WorkBucket)}};
            passes.Add(
                views.size(),
                {finish,
                 rg::ComputeCallback{
                     [pipeline = work.programs.compact->finalize, capacity = plan.capacity,
                      views](rg::ComputeContext& context)
                     {
                         const Finalize push{.capacity = capacity};
                         static_cast<void>(context.Dispatch(
                             pipeline, {1, 1, 1},
                             {.push = core::Bytes(push), .views = views, .inputLayout = &layout},
                             "Finalize work"));
                     }}});
            return {plan, buffers.list, bucket.version, buffers.diagnostics};
        }
    }

    std::variant<GeometryWorkPlan, GeometryWorkError>
    GeometryWorkPrograms::Plan(GeometryWorkRequest request, const SceneDesc& scene,
                               const SceneStorageLimits& limits, uint64_t maxBufferBytes) const
    {
        const rhi::ComputePipelineHandle missing{};
        if (stages.fixed != bool(fixed) || stages.compact != bool(compact) ||
            (!fixed && !compact) ||
            (fixed && (fixed->clear == missing || fixed->generate == missing)) ||
            (compact && (compact->clear.pipeline == missing ||
                         compact->append.pipeline == missing || compact->finalize == missing)))
        {
            return GeometryWorkError{"geometryWork", "programs", 0, 1};
        }
        const auto* receiver = compact ? compact->inspection.get() : nullptr;
        if (stages.consume != bool(consumer) ||
            (consumer && (!compact || consumer->clear.pipeline == missing ||
                          consumer->consume.pipeline == missing)))
        {
            return GeometryWorkError{"consumer", "programs", 0, 1};
        }
        const auto inspection = receiver ? receiver->layout : WorkInspectionLayout{};
        if (compact && compact->list &&
            (!fixed || !compact->list->state || inspection.listSuffixEntries ||
             inspection.instanceStrideBytes))
        {
            return GeometryWorkError{"list", "import", 1, 0};
        }
        const bool instances = inspection.instanceStrideBytes != 0;
        const bool items = inspection.itemStrideBytes != 0;
        if ((receiver && !inspection.Enabled()) ||
            (compact &&
             (bool(compact->clear.bindings) != (instances || inspection.listSuffixEntries) ||
              bool(compact->append.bindings) != instances)) ||
            (consumer && (bool(consumer->clear.bindings) != items ||
                          bool(consumer->consume.bindings) != items)))
        {
            return GeometryWorkError{"inspection", "layout", 0, 1};
        }
        const bool clearList = !compact || !compact->list || compact->list->initialize;
        return PlanGeometryWork(scene, stages, request, limits, maxBufferBytes, inspection,
                                clearList);
    }

    WorkCopySources
    GeometryWork::AddComputePasses(rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
                                   ScenePasses& passes, const PreparedSceneView& view,
                                   const std::optional<GeometrySource>& geometry) const
    {
        WorkCopySources sources;
        if (plan.stages.fixed)
        {
            const auto before = passes.GetViewCount();
            sources.fixed = programs.fixed->AddPasses(graph, passes, view, plan.fixedBytes,
                                                      plan.request.frustumCulling);
            sources.detailedViews += passes.GetViewCount() - before;
        }
        if (plan.stages.compact)
        {
            auto cleared = ClearCompact(graph, passes, imports, *programs.compact, plan);
            const auto outputs = AppendCompact(graph, passes, view, *this, cleared, sources);
            const auto batch = FinalizeCompact(graph, passes, *this, outputs, sources);
            sources.list = batch.list;
            sources.bucket = batch.bucket;
            sources.counts = outputs.counts;
            sources.diagnostics = batch.diagnostics;
            sources.instanceData = outputs.instanceData;
            if (plan.checkBytes)
            {
                const auto before = passes.GetViewCount();
                const auto consumed =
                    programs.consumer->AddPasses(graph, passes, view, geometry, batch);
                sources.detailedViews += passes.GetViewCount() - before;
                sources.checks = consumed.checks;
                sources.itemData = consumed.itemData;
                sources.diagnostics = consumed.diagnostics;
            }
        }
        return sources;
    }

    std::optional<WorkReadbackFailure>
    GeometryWork::AddReadbackPasses(rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
                                    ScenePasses& passes, SceneReadbackCopies& copies,
                                    rhi::Device& device, const WorkCopySources& sources) const
    {
        auto& work = copies.destinations.work;
        work.inspection = programs.compact ? programs.compact->inspection : nullptr;
        for (const auto& role : kWorkReadbacks)
        {
            const auto bytes = plan.*role.bytes;
            if (!bytes)
            {
                continue;
            }
            const auto& source = sources.*role.source;
            auto target = copies.Add(graph, imports, passes, device, source.value(), bytes,
                                     role.bufferName, role.passName);
            if (auto* error = std::get_if<rhi::RhiError>(&target))
            {
                return WorkReadbackFailure{std::move(*error), role};
            }
            (work.*role.target).emplace(std::get<SceneReadback>(std::move(target)));
        }
        return {};
    }
}
