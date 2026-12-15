#include "WorkConsumption.h"
#include "WorkPush.h"

#include <origo/core/Bytes.h>

namespace origo::render::detail
{
    namespace rg = rendergraph;

    ConsumedWork WorkConsumer::AddPasses(rg::Graph& graph, ScenePasses& passes,
                                         const PreparedSceneView& view,
                                         const std::optional<GeometrySource>& geometry,
                                         const CompactWorkBatch& batch, uint32_t parameter) const
    {
        using Clear = SceneAbi::ClearWorkChecksIndices;
        using Consume = SceneAbi::ConsumeWorkIndices;
        constexpr auto compute = rhi::PipelineStage::ComputeShader;
        constexpr rg::AccessUse uav{rg::Usage::StructuredUav, compute};
        constexpr rg::AccessUse srv{rg::Usage::ShaderResource, compute};
        constexpr auto output = rhi::DescriptorKind::StructuredBufferUav;
        constexpr auto input = rhi::DescriptorKind::StructuredBufferSrv;
        const auto& plan = batch.plan;
        const auto groups = PlanSceneDispatch(plan.capacity).groupsX;
        const rhi::BufferRange checks{0, plan.checkBytes};
        const rhi::BufferRange itemData{0, plan.itemDataBytes};
        const auto reset = graph.AddPass("Clear work checks", rg::PassKind::Compute);
        std::vector<rg::ViewBinding> initial;
        initial.reserve(1 + (plan.itemDataBytes != 0));
        const auto initialize =
            [&](const char* name, rhi::BufferRange range, uint32_t offset, uint32_t stride)
        {
            const auto buffer = graph.CreateBuffer(
                name, {range.sizeBytes, rhi::MemoryUsage::GpuOnly,
                       rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::CopySource});
            const auto write =
                graph.Write(reset, buffer, uav, range, rg::WriteCoverage::FullOverwrite);
            initial.push_back({write.token, output, offset, range, stride});
            return write.version;
        };
        ConsumedWork work{
            initialize("Work checks", checks, offsetof(Clear, checks), sizeof(SceneAbi::WorkCheck)),
            {},
            batch.diagnostics};
        if (plan.itemDataBytes)
        {
            work.itemData = initialize("Work item data", itemData, offsetof(WorkPush<Clear>, data),
                                       plan.inspection.itemStrideBytes);
        }
        const auto clearViews = initial.size();
        const bool extended = work.itemData.has_value();
        passes.Add(clearViews,
                   {reset, rg::ComputeCallback{
                               [pipeline = clear, capacity = plan.capacity, groups, extended,
                                views = std::move(initial)](rg::ComputeContext& context)
                               {
                                   const WorkPush<Clear> push{.indices = {.capacity = capacity}};
                                   static_cast<void>(context.Dispatch(
                                       pipeline, {groups, 1, 1},
                                       {.push = push.Bytes(extended), .views = views},
                                       "Clear work checks"));
                               }}});

        // Only absence of enabled draws is known here. GPU culling never skips this dispatch.
        if (!geometry)
        {
            return work;
        }
        const auto pass = graph.AddPass("Consume work", rg::PassKind::Compute);
        const auto command = view.Read(graph, pass, compute, compute);
        const rhi::BufferRange list{0, plan.listBytes};
        const rhi::BufferRange bucket{0, plan.bucketBytes};
        std::vector<rg::ViewBinding> views;
        // Geometry, list and bucket are read. Checks and diagnostics are updated.
        constexpr size_t kInputs = 3;
        constexpr size_t kOutputs = 2;
        views.reserve(kInputs + kOutputs + work.itemData.has_value());
        views.push_back({graph.Read(pass, geometry->version, srv, geometry->range),
                         rhi::DescriptorKind::RawBufferSrv, offsetof(Consume, geometryData),
                         geometry->range});
        views.push_back({graph.Read(pass, batch.list, srv, list), input, offsetof(Consume, items),
                         list, sizeof(SceneAbi::WorkItem)});
        views.push_back({graph.Read(pass, batch.bucket, srv, bucket), input,
                         offsetof(Consume, bucket), bucket, sizeof(SceneAbi::WorkBucket)});
        const auto update = [&](rg::BufferVersion& version, rhi::BufferRange range, uint32_t offset,
                                uint32_t stride)
        {
            const auto write = graph.ReadWrite(pass, version, uav, range);
            views.push_back({write.token, output, offset, range, stride});
            version = write.version;
        };
        update(work.checks, checks, offsetof(Consume, checks), sizeof(SceneAbi::WorkCheck));
        update(work.diagnostics, {0, plan.diagnosticsBytes}, offsetof(Consume, diagnostics),
               sizeof(SceneAbi::WorkDiagnostics));
        if (work.itemData)
        {
            update(*work.itemData, itemData, offsetof(WorkPush<Consume>, data),
                   plan.inspection.itemStrideBytes);
        }
        const auto consumeViews = views.size();
        passes.Add(
            consumeViews,
            {pass, rg::ComputeCallback{
                       [pipeline = consume, command, capacity = plan.capacity, parameter, extended,
                        groups, views = std::move(views)](rg::ComputeContext& context)
                       {
                           const WorkPush<Consume> push{.indices = {.capacity = capacity},
                                                        .parameter = parameter};
                           static_cast<void>(command.Dispatch(context, pipeline, {groups, 1, 1},
                                                              push.Bytes(extended), views,
                                                              "Consume work"));
                       }}});
        return work;
    }
}
