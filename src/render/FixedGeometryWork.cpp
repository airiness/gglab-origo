#include "FixedGeometryWork.h"
#include "GeometryWorkPlan.h"

#include <origo/core/Bytes.h>

namespace origo::render::detail
{
    namespace rg = rendergraph;

    rg::BufferVersion FixedGeometryWork::AddPasses(rg::Graph& graph, ScenePasses& passes,
                                                   const PreparedSceneView& view, uint64_t bytes,
                                                   bool frustumCulling) const
    {
        const auto& root = view.GetConstants().scene;
        const rhi::BufferRange range{0, bytes};
        constexpr auto compute = rhi::PipelineStage::ComputeShader;
        constexpr rg::AccessUse uav{rg::Usage::StructuredUav, compute};
        const auto storage =
            graph.CreateBuffer("Fixed geometry work",
                               {range.sizeBytes, rhi::MemoryUsage::GpuOnly,
                                rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::CopySource});
        const auto binding = [range](rg::AccessToken output, uint32_t offset)
        {
            return rg::ViewBinding{output, rhi::DescriptorKind::StructuredBufferUav, offset, range,
                                   sizeof(SceneAbi::WorkItem)};
        };
        const auto reset = graph.AddPass("Clear fixed work", rg::PassKind::Compute);
        const auto initial =
            graph.Write(reset, storage, uav, range, rg::WriteCoverage::FullOverwrite);
        const auto clearOutput = binding(initial.token, offsetof(SceneAbi::ClearIndices, table));
        passes.Add(1,
                   {reset, rg::ComputeCallback{
                               [pipeline = clear, capacity = root.materialMapCapacity,
                                output = clearOutput](rg::ComputeContext& context)
                               {
                                   const SceneAbi::ClearIndices push{.capacity = capacity};
                                   static_cast<void>(context.Dispatch(
                                       pipeline, {PlanWorkDispatch(push.capacity).groupsX, 1, 1},
                                       {.push = core::Bytes(push), .views = std::span{&output, 1}},
                                       "Clear fixed work"));
                               }}});

        const auto build = graph.AddPass("Build fixed work", rg::PassKind::Compute);
        const auto command = view.Read(graph, build, compute, compute);
        const auto result = graph.ReadWrite(build, initial.version, uav, range);
        const auto buildOutput =
            binding(result.token, offsetof(SceneAbi::FixedWorkIndices, output));
        const SceneAbi::FixedWorkIndices indices{.frustumCulling = frustumCulling ? 1u : 0u};
        passes.Add(1, {build, rg::ComputeCallback{
                                  [pipeline = generate, command, indices,
                                   groups = PlanWorkDispatch(root.instanceCapacity).groupsX,
                                   output = buildOutput](rg::ComputeContext& context)
                                  {
                                      static_cast<void>(command.Dispatch(
                                          context, pipeline, {groups, 1, 1}, core::Bytes(indices),
                                          std::span{&output, 1}, "Build fixed work"));
                                  }}});
        return result.version;
    }
}
