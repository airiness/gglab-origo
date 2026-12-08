#include "SceneProbe.h"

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
    SceneProbe::AddPasses(rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
                          std::vector<rg::PassCallback>& callbacks, rhi::Device& device,
                          rhi::ComputePipelineHandle pipeline, const SceneRootBinding& binding,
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
        m_Buffers.reserve(queries.size());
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

            auto created = device.CreateReadbackBuffer(kProbeBytes.sizeBytes);
            if (auto* error = std::get_if<rhi::RhiError>(&created))
            {
                return std::move(*error);
            }
            const auto handle =
                m_Buffers.emplace_back(std::get<rhi::OwnedBuffer>(std::move(created))).GetHandle();
            auto& owner = m_Imports.emplace_back(handle);
            const auto host = graph.ImportBuffer("Scene probe readback", handle,
                                                 {kProbeBytes.sizeBytes, rhi::MemoryUsage::Readback,
                                                  rhi::BufferUsage::CopyDestination},
                                                 owner.GetSnapshot());
            rg::AddImportBinding(imports, {host.GetResourceIndex(), owner});
            const auto copy = graph.AddPass("Copy scene probe result", rg::PassKind::Copy);
            const auto source =
                graph.Read(copy, output.version, {rg::Usage::CopySource}, kProbeBytes);
            const auto target =
                graph.Write(copy, host, {rg::Usage::CopyDestination}, kProbeBytes, kFull);
            callbacks.push_back(
                {copy,
                 rg::CopyCallback{[source, destination = target.token](rg::CopyContext& context)
                                  {
                                      static_cast<void>(context.CopyBuffer(
                                          source, destination, {0, 0, kProbeBytes.sizeBytes}));
                                  }}});
            graph.Export(target.version, {rg::Usage::HostRead}, kProbeBytes);
        }
        callbacks.push_back(
            {probe, rg::ComputeCallback{[pipeline, command, queries,
                                         outputs = std::move(outputs)](rg::ComputeContext& context)
                                        {
                                            for (size_t i = 0; i < queries.size(); ++i)
                                            {
                                                const SceneAbi::ProbeIndices push{
                                                    .instanceSlot = queries[i].instanceSlot,
                                                    .sectionIndex = queries[i].sectionIndex};
                                                if (command.Dispatch(
                                                        context, pipeline, {1, 1, 1},
                                                        std::as_bytes(std::span{&push, 1}),
                                                        std::span{&outputs[i], 1}, "Probe scene"))
                                                {
                                                    return;
                                                }
                                            }
                                        }}});
        return {};
    }

    SceneProbeReadbacks
    SceneProbe::TakeReadbacks(std::vector<rg::RecordedReadback> records) noexcept
    {
        return {std::move(m_Buffers), std::move(records)};
    }
}
