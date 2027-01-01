#include "MeshEvidence.h"
#include "MeshProbeLayout.h"
#include "SceneShaderTarget.h"

#include <SceneTestShaders/MeshGroupMarkers.h>
#include <origo/core/BinaryFile.h>
#include <origo/core/Bytes.h>

namespace origo::render::test::mesh
{
    namespace marker = shader::ids::SceneTestShaders::MeshGroupMarkers;
    using MarkerPush = SceneAbi::MeshDrawIndices;

    rhi::OwnedMeshPipeline MarkerPipeline(rhi::Device& device, const fs::path& probes)
    {
        const auto target = detail::GetSceneShaderTarget(device.GetBindlessInfo()->strategy);
        const auto bytes = Take(core::ReadBinaryFile(probes / "MeshGroupMarkers.orsc"));
        const auto container = Take(shader::ShaderContainer::Open(bytes));
        const auto stage = [&](shader::ShaderStage type)
        {
            const auto entry =
                Take(container.FindEntry({marker::kProgramId, marker::kLayoutSignature},
                                         target.MakeKey(marker::kDefaultVariantId, type)));
            Require(!entry.passSizeBytes && entry.pushSizeBytes == sizeof(MarkerPush),
                    "Unexpected marker layout");
            return entry;
        };
        const auto ms = stage(shader::ShaderStage::Mesh);
        const auto ps = stage(shader::ShaderStage::Fragment);
        constexpr uint32_t words = 12;
        Require(ms.entryPoint == "emitMarkers" && ps.entryPoint == "writeMarker" &&
                    ms.threadGroupSize == std::array{16u, 1u, 1u} &&
                    ms.maxOutputVertices == 3 * words && ms.maxOutputPrimitives == words,
                "Unexpected marker stage or bounds");
        return Take(device.CreateMeshPipeline({target.DescribeStage(ms, 0, sizeof(MarkerPush)),
                                               target.DescribeStage(ps, 0, sizeof(MarkerPush)),
                                               ms.threadGroupSize, ms.maxOutputVertices,
                                               ms.maxOutputPrimitives}));
    }

    void AddMarkers(rg::Graph& graph, detail::ScenePasses& passes, const MarkerInputs& inputs,
                    uint32_t capacity, rhi::MeshPipelineHandle pipeline)
    {
        constexpr uint32_t groups = 12; // Two cubes with one group per face.
        static_assert(groups <= kSide && kSide == 64);
        Require(capacity && capacity <= groups, "Invalid marker fixture capacity");
        const auto pass = graph.AddPass("Mark mesh groups", rg::PassKind::Graphics);
        const auto texture =
            graph.CreateTexture("Group markers", {kSide, kSide, rhi::TextureFormat::Rgba8Unorm,
                                                  rhi::TextureUsage::ColorAttachment});
        const auto color = graph.UseAttachment(pass, texture, {}, {}).token;
        const auto args = graph.Read(pass, inputs.arguments, {rg::Usage::IndirectArgument},
                                     rhi::BufferRange{0, sizeof(rhi::MeshIndirectRecord)});
        const auto view = [&](rg::BufferVersion input, uint32_t offset, uint32_t count)
        {
            constexpr uint32_t stride = 16;
            const rhi::BufferRange range{0, count * stride};
            const auto token = graph.Read(
                pass, input, {rg::Usage::ShaderResource, rhi::PipelineStage::MeshShader}, range);
            return rg::ViewBinding{token, rhi::DescriptorKind::StructuredBufferSrv, offset, range,
                                   stride};
        };
        const std::array views{view(inputs.items, offsetof(MarkerPush, items), capacity),
                               view(inputs.bucket, offsetof(MarkerPush, bucket), 1),
                               view(inputs.groups, offsetof(MarkerPush, groups), groups),
                               view(inputs.header, offsetof(MarkerPush, header), 1)};
        passes.Add(
            views.size(),
            {pass, rg::GraphicsCallback{
                       [=](rg::GraphicsContext& context)
                       {
                           using enum rg::PushFieldKind;
                           constexpr std::array fields{
                               rg::PushField{"items", offsetof(MarkerPush, items), View},
                               rg::PushField{"bucket", offsetof(MarkerPush, bucket), View},
                               rg::PushField{"groups", offsetof(MarkerPush, groups), View},
                               rg::PushField{"header", offsetof(MarkerPush, header), View},
                               rg::PushField{"capacity", offsetof(MarkerPush, capacity), Uint32},
                               rg::PushField{"groupCapacity", offsetof(MarkerPush, groupCapacity),
                                             Uint32}};
                           const rg::ShaderInputLayout layout{marker::kProgramId,
                                                              marker::kDefaultVariantId, fields};
                           const MarkerPush push{.capacity = capacity, .groupCapacity = groups};
                           static_cast<void>(context.DrawMeshIndirect(
                               color, pipeline, args, {0, 0, kSide, kSide}, {0, 0, kSide, kSide},
                               {.push = core::Bytes(push), .views = views, .inputLayout = &layout},
                               "Mark mesh groups"));
                       }}});
    }
}
