#include "FixedGeometryWork.h"

#include <origo/core/Bytes.h>

namespace origo::render::detail
{
    namespace rg = rendergraph;

    std::optional<rhi::RhiError>
    FixedGeometryWork::AddPasses(rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
                                 ScenePasses& passes, SceneReadbackCopies& copies,
                                 rhi::Device& device, const PreparedSceneView& view) const
    {
        // The table plan already checked both dispatch counts and a whole view at this stride.
        static_assert(sizeof(SceneAbi::WorkItem) == sizeof(SceneAbi::MaterialMapRecord));
        const auto& root = view.GetConstants().scene;
        const rhi::BufferRange range{0, sizeof(SceneAbi::WorkItem) *
                                            uint64_t{root.materialMapCapacity}};
        constexpr auto compute = rhi::PipelineStage::ComputeShader;
        constexpr rg::AccessUse uav{rg::Usage::StructuredUav, compute};
        const auto storage =
            graph.CreateBuffer("Fixed geometry work",
                               {range.sizeBytes, rhi::MemoryUsage::GpuOnly,
                                rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::CopySource});
        const auto binding = [range](rg::AccessToken output)
        {
            return rg::ViewBinding{output, rhi::DescriptorKind::StructuredBufferUav,
                                   offsetof(SceneAbi::ClearIndices, table), range,
                                   sizeof(SceneAbi::WorkItem)};
        };
        const auto reset = graph.AddPass("Clear fixed work", rg::PassKind::Compute);
        const auto initial =
            graph.Write(reset, storage, uav, range, rg::WriteCoverage::FullOverwrite);
        passes.Add(1,
                   {reset, rg::ComputeCallback{
                               [pipeline = clear, capacity = root.materialMapCapacity,
                                output = binding(initial.token)](rg::ComputeContext& context)
                               {
                                   const SceneAbi::ClearIndices push{.capacity = capacity};
                                   static_cast<void>(context.Dispatch(
                                       pipeline, {PlanSceneDispatch(push.capacity).groupsX, 1, 1},
                                       {.push = core::Bytes(push), .views = std::span{&output, 1}},
                                       "Clear fixed work"));
                               }}});

        const auto build = graph.AddPass("Build fixed work", rg::PassKind::Compute);
        const auto command = view.Read(graph, build, compute, compute);
        const auto result = graph.ReadWrite(build, initial.version, uav, range);
        passes.Add(1, {build, rg::ComputeCallback{
                                  [pipeline = generate, command,
                                   groups = PlanSceneDispatch(root.instanceCapacity).groupsX,
                                   output = binding(result.token)](rg::ComputeContext& context)
                                  {
                                      const SceneAbi::ClearIndices indices{};
                                      static_cast<void>(command.Dispatch(
                                          context, pipeline, {groups, 1, 1}, core::Bytes(indices),
                                          std::span{&output, 1}, "Build fixed work"));
                                  }}});
        if (readback)
        {
            auto target = copies.Add(graph, imports, passes, device, result.version,
                                     range.sizeBytes, "Fixed work readback", "Copy fixed work");
            if (auto* error = std::get_if<rhi::RhiError>(&target))
            {
                return std::move(*error);
            }
            copies.destinations.fixed.emplace(std::get<SceneReadback>(std::move(target)));
        }
        return {};
    }
}
