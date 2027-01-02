#include "SceneVisibility.h"

#include <origo/core/Require.h>

#include <array>
#include <iostream>

namespace
{
    using namespace origo;
    using namespace render;
    using core::Require;
    namespace rg = rendergraph;

    // The independent pixel reader unpacks the bound tables directly from little-endian bytes.
    static_assert(sizeof(SceneAbi::InstanceRecord) == 96);
    static_assert(offsetof(SceneAbi::InstanceRecord, geometrySlot) == 4);
    static_assert(offsetof(SceneAbi::InstanceRecord, geometryGeneration) == 8);
    static_assert(offsetof(SceneAbi::InstanceRecord, flags) == 12);
    static_assert(offsetof(SceneAbi::InstanceRecord, materialMapBase) == 80);
    static_assert(sizeof(SceneAbi::GeometryRecord) == 48);
    static_assert(offsetof(SceneAbi::GeometryRecord, sectionCount) == 12);
    static_assert(sizeof(SceneAbi::GeometryAddress) == 32);
    static_assert(offsetof(SceneAbi::GeometryAddress, sectionOffsetBytes) == 28);
    static_assert(sizeof(SceneAbi::MaterialMapRecord) == 16);
    static_assert(offsetof(SceneAbi::MaterialMapRecord, materialGeneration) == 4);
    static_assert(sizeof(SceneAbi::MaterialRecord) == 32);
    static_assert(offsetof(SceneAbi::MaterialRecord, baseColor) == 16);
    static_assert(sizeof(SceneAbi::WorkItem) == 16);
    static_assert(offsetof(SceneAbi::WorkItem, sectionIndex) == 4);
    static_assert(offsetof(SceneAbi::WorkItem, instanceGeneration) == 8);
    static_assert(offsetof(SceneAbi::WorkItem, geometryGeneration) == 12);
    static_assert(sizeof(SceneAbi::WorkBucket) == 16);
    static_assert(offsetof(SceneAbi::WorkBucket, overflow) == 12);
    static_assert(sizeof(SceneAbi::MeshGroup) == 16);
    static_assert(offsetof(SceneAbi::MeshGroup, workIndex) == 0);
    static_assert(offsetof(SceneAbi::MeshGroup, firstTriangleOffset) == 4);
    static_assert(offsetof(SceneAbi::MeshGroup, triangleCount) == 8);
    static_assert(offsetof(SceneAbi::MeshGroup, reservedZero) == 12);
    static_assert(sizeof(SceneAbi::MeshDrawHeader) == 16);
    static_assert(offsetof(SceneAbi::MeshDrawHeader, serialLow) == 8);
    static_assert(offsetof(SceneAbi::MeshDrawHeader, serialHigh) == 12);
    static_assert(sizeof(SceneAbi::MeshDrawIndices) == 32);
    static_assert(offsetof(SceneAbi::MeshDrawIndices, visibility) == 28);
    static_assert(sizeof(SceneAbi::ResolveVisibilityIndices) == 48);
    static_assert(offsetof(SceneAbi::ResolveVisibilityIndices, clearColor) == 32);
    static_assert(SceneAbi::kMeshTrianglesPerGroup == 16 && SceneAbi::kMeshVerticesPerGroup == 48);
    static_assert(SceneAbi::kMeshRowWidth == 32768 && SceneAbi::kVisibilityTriangleBits == 7);
    static_assert(SceneAbi::kVisibilityBackground == 0xffffffffu);

    void CheckClear(const rg::PlannedPass& pass, rg::ResourceIndex resource,
                    std::array<float, 4> expected)
    {
        Require(pass.kind == rg::PassKind::Graphics && pass.accesses.size() == 1,
                "Static clear must have exactly one attachment and no shader inputs");
        const auto& write = pass.accesses.front();
        Require(write.output && write.output->resource == resource &&
                    write.use.usage == rg::Usage::ColorAttachment &&
                    write.coverage == rg::WriteCoverage::FullOverwrite && write.attachment &&
                    write.attachment->load == rhi::AttachmentLoadOp::Clear &&
                    write.attachment->store == rhi::AttachmentStoreOp::Store &&
                    write.attachment->clearColor == expected,
                "Wrong clear value, store or output version");
    }

    void CheckEmptyView(bool effect, bool stale)
    {
        rg::Graph graph;
        detail::ScenePasses passes;
        // Without any candidates the four tables need no definitions or descriptors.
        const auto table = graph.CreateBuffer(
            "Unused tables", {16, rhi::MemoryUsage::GpuOnly, rhi::BufferUsage::ShaderRead});
        const SceneViewDesc desc{.extent = {13, 7}, .clearColor = {0.25f, 0.5f, 0.75f, 0}};
        const detail::PreparedSceneView view(desc, {table, table, table, table});
        constexpr auto format = rhi::TextureFormat::Rgba8Unorm;
        constexpr auto usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        const rhi::TextureDesc spec{desc.extent.width, desc.extent.height, format, usage};
        const auto output = graph.CreateTexture("Output", spec);
        const auto target = effect ? graph.CreateTexture("Intermediate", spec) : output;
        const auto result =
            detail::AddVisibilityPasses(graph, passes, view, nullptr, {}, {}, target);
        Require(passes.GetCallbacks().empty() && passes.GetViewCount() == 0,
                "Static empty view allocated descriptors or scheduled draw callbacks");
        const auto codes = result.visibility.version.GetResourceIndex();
        Require(codes != target.GetResourceIndex() && result.color.version != target &&
                    result.color.version.GetResourceIndex() == target.GetResourceIndex(),
                "Visibility and color must have separate versions");

        constexpr rg::AccessUse sampled{rg::Usage::Sampled, rhi::PipelineStage::FragmentShader};
        auto source = stale ? target : result.color.version;
        if (effect)
        {
            const auto process = graph.AddPass("Application color", rg::PassKind::Graphics);
            for (const auto token : {result.color.token, result.visibility.token})
            {
                const auto error = graph.ValidateAccessToken(process, token);
                Require(error && error->code == rg::DiagnosticCode::ForeignAccessToken,
                        "Application pass accepted an attachment token from another pass");
            }
            static_cast<void>(graph.Read(process, source, sampled, rg::TextureRange{}));
            source = graph.UseAttachment(process, output, {}, {}).version;
        }
        graph.Export(source, sampled, {});
        const auto compiled = graph.Compile();
        if (stale)
        {
            const auto* error = std::get_if<rg::GraphDiagnostic>(&compiled);
            Require(error && error->code == rg::DiagnosticCode::StaleRead &&
                        error->requestedVersion &&
                        error->requestedVersion->resource == target.GetResourceIndex(),
                    "Reading the target from before the clear must fail");
            return;
        }
        const auto& plan = std::get<rg::ExecutionPlan>(compiled);
        const auto stages = plan.GetPasses();
        Require(stages.size() == (effect ? 3u : 2u), "Unexpected empty view pass count");
        CheckClear(stages[0], codes, {1, 1, 1, 1});
        CheckClear(stages[1], target.GetResourceIndex(), desc.clearColor);
        const auto& vb = std::get<rhi::TextureDesc>(plan.GetResources()[codes].spec);
        Require(rhi::GetMipExtent(vb, 0) == desc.extent && vb.format == format &&
                    vb.mipCount == 1 && vb.layerCount == 1 && (vb.usage & usage) == usage,
                "Visibility must be a full-view linear sampleable attachment");
        Require(plan.GetExports().size() == 1 &&
                    plan.GetExports()[0].input.resource == output.GetResourceIndex() &&
                    plan.GetExports()[0].sources.size() == 1 &&
                    plan.GetExports()[0].sources[0].producer == stages.size() - 1,
                "The last color writer must reach the export");
        if (effect)
        {
            Require(stages[2].accesses[0].input == stages[1].accesses[0].output,
                    "Application pass missed the new color");
        }
        const auto sync = rg::PlanSynchronization(plan);
        Require(std::holds_alternative<rg::SynchronizationPlan>(sync),
                "Color handoff has no synchronization plan");
    }
}

int main()
{
    try
    {
        for (const bool effect : {false, true})
        {
            CheckEmptyView(effect, false);
            CheckEmptyView(effect, true);
            CheckEmptyView(effect, false);
        }
        std::cout << "Empty visibility, color handoff and stale reads passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
