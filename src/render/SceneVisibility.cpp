#include "SceneVisibility.h"

#include <SceneShaders/ResolveVisibility.h>
#include <origo/core/Bytes.h>
#include <origo/shader/BindlessAbi.h>

#include <algorithm>
#include <array>
#include <cstddef>

namespace origo::render::detail
{
    namespace
    {
        namespace rg = rendergraph;
        namespace program = shader::ids::SceneShaders::ResolveVisibility;
        using Push = SceneAbi::ResolveVisibilityIndices;
        using Draw = SceneAbi::MeshDrawIndices;
        constexpr auto kFragment = rhi::PipelineStage::FragmentShader;
        constexpr auto kView = rg::PushFieldKind::View;
        static_assert(offsetof(Push, draw) == 0);
        static_assert(program::kDefaultFragmentPassSizeBytes ==
                      sizeof(SceneAbi::SceneViewConstants));
        static_assert(program::kDefaultFragmentPushSizeBytes == sizeof(Push));
        static_assert(sizeof(Push) <= shader::bindless::kPushDataSizeBytes);
        constexpr std::array kFields{
            rg::PushField{"geometryData", offsetof(Draw, geometryData), kView},
            rg::PushField{"items", offsetof(Draw, items), kView},
            rg::PushField{"bucket", offsetof(Draw, bucket), kView},
            rg::PushField{"groups", offsetof(Draw, groups), kView},
            rg::PushField{"header", offsetof(Draw, header), kView},
            rg::PushField{"capacity", offsetof(Draw, capacity), rg::PushFieldKind::Uint32},
            rg::PushField{"groupCapacity", offsetof(Draw, groupCapacity),
                          rg::PushFieldKind::Uint32},
            rg::PushField{"visibility", offsetof(Draw, visibility), kView}};
        constexpr rg::ShaderInputLayout kResolveLayout{program::kProgramId,
                                                       program::kDefaultVariantId, kFields};

        auto ReadResolveInputs(rg::Graph& graph, rg::PassHandle pass, const MeshDrawBatch& batch,
                               rg::TextureVersion visibility)
        {
            constexpr rg::AccessUse read{rg::Usage::ShaderResource, kFragment};
            const auto structured = [&](const MeshBuffer& source, uint32_t offset, uint32_t stride)
            {
                return rg::ViewBinding{graph.Read(pass, source.version, read, source.range),
                                       rhi::DescriptorKind::StructuredBufferSrv, offset,
                                       source.range, stride};
            };
            const auto& geometry = batch.geometry;
            return std::array{
                rg::ViewBinding{graph.Read(pass, geometry.version, read, geometry.range),
                                rhi::DescriptorKind::RawBufferSrv, offsetof(Draw, geometryData),
                                geometry.range},
                structured(batch.items, offsetof(Draw, items), sizeof(SceneAbi::WorkItem)),
                structured(batch.bucket, offsetof(Draw, bucket), sizeof(SceneAbi::WorkBucket)),
                structured(batch.groups, offsetof(Draw, groups), sizeof(SceneAbi::MeshGroup)),
                structured(batch.header, offsetof(Draw, header), sizeof(SceneAbi::MeshDrawHeader)),
                rg::ViewBinding{graph.Read(pass, visibility, {rg::Usage::Sampled, kFragment},
                                           rg::TextureRange{}),
                                rhi::DescriptorKind::SampledTexture, offsetof(Draw, visibility)}};
        }
    }

    VisibilityOutputs AddVisibilityPasses(rg::Graph& graph, ScenePasses& passes,
                                          const PreparedSceneView& view, const MeshDrawBatch* batch,
                                          rhi::MeshPipelineHandle visibility,
                                          rhi::GraphicsPipelineHandle resolve,
                                          rg::TextureVersion target)
    {
        const auto& desc = view.GetView();
        const auto [width, height] = desc.extent;
        constexpr auto usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                               rhi::TextureUsage::CopySource;
        const auto image = graph.CreateTexture(
            "Visibility", {width, height, rhi::TextureFormat::Rgba8Unorm, usage});
        const auto raster = graph.AddPass("Mesh visibility", rg::PassKind::Graphics);
        const auto codes = graph.UseAttachment(raster, image, {}, {.clearColor = {1, 1, 1, 1}});
        if (batch)
        {
            const auto depth = graph.CreateTexture(
                "Visibility Depth",
                {width, height, rhi::TextureFormat::D32Float, rhi::TextureUsage::DepthAttachment});
            static_cast<void>(graph.UseAttachment(raster, depth, {rg::TextureAspect::Depth},
                                                  {.store = rhi::AttachmentStoreOp::Discard}));
            AddMeshDraw(graph, passes, raster, codes.token, view, *batch, visibility);
        }

        const auto pass = graph.AddPass("Resolve visibility", rg::PassKind::Graphics);
        const auto color = graph.UseAttachment(pass, target, {}, {.clearColor = desc.clearColor});
        // A statically empty view still defines both attachments. GPU culling never takes this path.
        if (batch)
        {
            const auto root = view.Read(graph, pass, kFragment, kFragment);
            const auto bindings = ReadResolveInputs(graph, pass, *batch, codes.version);
            Push push{.draw = {.capacity = batch->capacity, .groupCapacity = batch->groupCapacity}};
            std::ranges::copy(desc.clearColor, push.clearColor.components);
            const rhi::DrawArguments draw{
                .vertexCount = 3,
                .viewport = {0, 0, static_cast<float>(width), static_cast<float>(height)},
                .scissor = {0, 0, width, height}};
            passes.Add(bindings.size(),
                       {pass, rg::GraphicsCallback{
                                  [root, bindings, push, draw, output = color.token,
                                   resolve](rg::GraphicsContext& commands)
                                  {
                                      static_cast<void>(root.Draw(
                                          commands, output, resolve, draw, core::Bytes(push),
                                          bindings, kResolveLayout, "Resolve visibility"));
                                  }}});
        }
        return {codes, color};
    }
}
