#include "SceneProbe.h"

#include <origo/core/Bytes.h>
#include <origo/rhi/Device.h>

namespace origo::render::detail
{
    namespace
    {
        namespace rg = rendergraph;
        constexpr auto kCompute = rhi::PipelineStage::ComputeShader;
        constexpr rg::AccessUse kUav{rg::Usage::StructuredUav, kCompute};
        constexpr auto kFull = rg::WriteCoverage::FullOverwrite;
        constexpr rhi::BufferRange kProbeBytes{0, sizeof(SceneAbi::ProbeResult)};
    }

    std::vector<rg::BufferVersion>
    AddSceneProbes(rg::Graph& graph, std::vector<rg::ImportBinding>& imports, ScenePasses& passes,
                   rhi::ComputePipelineHandle pipeline, const SceneRootBinding& binding,
                   const SceneTableVersions& versions, std::span<const SceneProbeQuery> queries)
    {
        if (queries.empty())
        {
            return {};
        }
        const auto root = binding.Import(graph, imports);
        const auto probe = graph.AddPass("Probe scene", rg::PassKind::Compute);
        const auto command = binding.Read(graph, probe, root, versions, kCompute, kCompute);
        std::vector<rg::ViewBinding> outputs;
        outputs.reserve(queries.size());
        std::vector<rg::BufferVersion> sources;
        sources.reserve(queries.size());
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

            sources.push_back(output.version);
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
        return sources;
    }

    std::optional<rhi::RhiError> AddProbeReadbacks(SceneReadbackCopies& copies, rg::Graph& graph,
                                                   std::vector<rg::ImportBinding>& imports,
                                                   ScenePasses& passes, rhi::Device& device,
                                                   std::span<const rg::BufferVersion> sources)
    {
        copies.destinations.probes.reserve(sources.size());
        for (const auto& source : sources)
        {
            auto readback =
                copies.Add(graph, imports, passes, device, source, kProbeBytes.sizeBytes,
                           "Scene probe readback", "Copy scene probe result");
            if (auto* error = std::get_if<rhi::RhiError>(&readback))
            {
                return std::move(*error);
            }
            copies.destinations.probes.push_back(std::get<SceneReadback>(std::move(readback)));
        }
        return {};
    }
}
