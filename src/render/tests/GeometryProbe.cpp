#include "GeometryProbe.h"

#include <origo/core/Bytes.h>

namespace origo::render::test
{
    namespace rg = rendergraph;

    rg::CaptureRequest GeometryProbe::AddPass(
        rg::Graph& graph, detail::ScenePasses& passes, const detail::SceneRootBinding& binding,
        rg::BufferVersion constants,
        const std::array<rg::BufferVersion, detail::kSceneTables.size()>& versions,
        const detail::SceneTableViews& views, detail::GeometrySource geometry) const
    {
        constexpr auto compute = rhi::PipelineStage::ComputeShader;
        constexpr rg::AccessUse srv{rg::Usage::ShaderResource, compute};
        constexpr rhi::BufferRange range{0, sizeof(SceneTestAbi::GeometryProbeResult)};
        const auto pass = graph.AddPass("Probe geometry", rg::PassKind::Compute);
        const auto read = [&](size_t i)
        { return graph.Read(pass, versions[i], srv, views[i].GetRange()); };
        const auto constant =
            graph.Read(pass, constants, {rg::Usage::ConstantBuffer, compute}, binding.GetSlice());
        const auto command = binding.Bind(constant, {read(0), read(1), read(2), read(3)});
        const auto input = graph.Read(pass, geometry.version, srv, geometry.range);
        const auto output = graph.Write(
            pass,
            graph.CreateBuffer("Geometry probe result",
                               {range.sizeBytes, rhi::MemoryUsage::GpuOnly,
                                rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::CopySource}),
            {rg::Usage::StructuredUav, compute}, range, rg::WriteCoverage::FullOverwrite);
        const std::array bindings{
            rg::ViewBinding{input, rhi::DescriptorKind::RawBufferSrv,
                            offsetof(SceneTestAbi::GeometryProbeIndices, geometryData),
                            geometry.range},
            rg::ViewBinding{output.token, rhi::DescriptorKind::StructuredBufferUav,
                            offsetof(SceneTestAbi::GeometryProbeIndices, output), range,
                            sizeof(SceneTestAbi::GeometryProbeResult)}};
        const SceneTestAbi::GeometryProbeIndices push{.instanceSlot = query.instanceSlot,
                                                      .sectionIndex = query.sectionIndex};
        passes.Add(
            bindings.size(),
            {pass, rg::ComputeCallback{
                       [command, pipeline = pipeline, push, bindings](rg::ComputeContext& context)
                       {
                           static_cast<void>(command.Dispatch(context, pipeline, {1, 1, 1},
                                                              core::Bytes(push), bindings,
                                                              "Probe geometry"));
                       }}});
        return {output.token, rg::PassBoundary::After, range};
    }
}
