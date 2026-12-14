#include "SceneProbe.h"

#include <origo/core/Bytes.h>
#include <origo/rhi/Device.h>

namespace origo::render::detail
{
    namespace
    {
        namespace rg = rendergraph;
        constexpr auto kCompute = rhi::PipelineStage::ComputeShader;
        constexpr rg::AccessUse kSrv{rg::Usage::ShaderResource, kCompute};
        constexpr rg::AccessUse kUav{rg::Usage::StructuredUav, kCompute};
        constexpr auto kFull = rg::WriteCoverage::FullOverwrite;
        constexpr rhi::BufferRange kProbeBytes{0, sizeof(SceneAbi::ProbeResult)};
    }

    std::optional<rhi::RhiError>
    AddSceneProbes(SceneReadbackCopies& copies, rg::Graph& graph,
                   std::vector<rg::ImportBinding>& imports, ScenePasses& passes,
                   rhi::Device& device, rhi::ComputePipelineHandle pipeline,
                   const SceneRootBinding& binding,
                   const std::array<rg::BufferVersion, kSceneTables.size()>& versions,
                   const SceneTableViews& views, std::span<const SceneProbeQuery> queries)
    {
        if (queries.empty())
        {
            return {};
        }
        const auto root = binding.Import(graph, imports);
        const auto probe = graph.AddPass("Probe scene", rg::PassKind::Compute);
        const auto constant =
            graph.Read(probe, root, {rg::Usage::ConstantBuffer, kCompute}, binding.GetSlice());
        const SceneTableReads reads{graph.Read(probe, versions[0], kSrv, views[0].GetRange()),
                                    graph.Read(probe, versions[1], kSrv, views[1].GetRange()),
                                    graph.Read(probe, versions[2], kSrv, views[2].GetRange()),
                                    graph.Read(probe, versions[3], kSrv, views[3].GetRange())};
        const auto command = binding.Bind(constant, reads);
        std::vector<rg::ViewBinding> outputs;
        outputs.reserve(queries.size());
        copies.destinations.probes.reserve(queries.size());
        for (size_t i = 0; i < queries.size(); ++i)
        {
            const auto output =
                graph.Write(probe,
                            graph.CreateBuffer(
                                "Scene probe result",
                                {kProbeBytes.sizeBytes, rhi::MemoryUsage::GpuOnly,
                                 rhi::BufferUsage::ShaderReadWrite | rhi::BufferUsage::CopySource}),
                            kUav, kProbeBytes, kFull);
            outputs.push_back({output.token, rhi::DescriptorKind::StructuredBufferUav,
                               offsetof(SceneAbi::ProbeIndices, output), kProbeBytes,
                               sizeof(SceneAbi::ProbeResult)});

            auto readback =
                copies.Add(graph, imports, passes, device, output.version, kProbeBytes.sizeBytes,
                           "Scene probe readback", "Copy scene probe result");
            if (auto* error = std::get_if<rhi::RhiError>(&readback))
            {
                return std::move(*error);
            }
            copies.destinations.probes.push_back(std::get<SceneReadback>(std::move(readback)));
        }
        const auto outputCount = outputs.size();
        passes.Add(
            outputCount,
            {probe,
             rg::ComputeCallback{
                 [pipeline, command, queries,
                  outputs = std::move(outputs)](rg::ComputeContext& context)
                 {
                     for (size_t i = 0; i < queries.size(); ++i)
                     {
                         const SceneAbi::ProbeIndices push{.instanceSlot = queries[i].instanceSlot,
                                                           .sectionIndex = queries[i].sectionIndex};
                         if (command.Dispatch(context, pipeline, {1, 1, 1}, core::Bytes(push),
                                              std::span{&outputs[i], 1}, "Probe scene"))
                         {
                             return;
                         }
                     }
                 }}});
        return {};
    }
}
