#include "BindlessRhiProbe.h"
#include "BindlessProbeShared.h"
#include "ContractTestSupport.h"

#include <BindlessProbe/DrawGeneratedVertices.h>
#include <BindlessProbe/GenerateVertices.h>
#include <origo/shader/ShaderContainer.h>

#include <iostream>

namespace origo::rhi::test
{
    namespace
    {
        using BindlessProbeAbi::GeneratedVertex;
        using BindlessProbeAbi::GeneratedVerticesPush;
        using tests::Check;
        using tests::Require;
        using tests::Take;
        namespace generate = shader::ids::BindlessProbe::GenerateVertices;
        namespace draw = shader::ids::BindlessProbe::DrawGeneratedVertices;

        static_assert(sizeof(GeneratedVertex) == 16);
        static_assert(generate::kDefaultComputePushSizeBytes == sizeof(GeneratedVerticesPush) &&
                      draw::kDefaultVertexPushSizeBytes == sizeof(GeneratedVerticesPush));

        constexpr uint32_t kVertexCount = 3;
        constexpr uint32_t kWidth = 32;
        constexpr uint32_t kHeight = 16;
        constexpr TextureDesc kTarget{kWidth, kHeight};
        constexpr DrawArguments kDraw{.vertexCount = kVertexCount,
                                      .viewport = {0, 0, kWidth, kHeight},
                                      .scissor = {0, 0, kWidth, kHeight}};
        constexpr AccessScope kCopyRead{PipelineStage::Copy, Access::CopyRead};
        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kComputeWrite{PipelineStage::ComputeShader, Access::ShaderReadWrite};
        constexpr AccessScope kVertexRead{PipelineStage::VertexShader, Access::ShaderRead};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr AccessScope kHostRead{PipelineStage::Host, Access::HostRead};

        template <typename T> T TakeShader(std::variant<T, shader::ContainerError> result)
        {
            if (const auto* error = std::get_if<shader::ContainerError>(&result))
            {
                throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
            }
            return std::get<T>(std::move(result));
        }

        struct OffscreenResult
        {
            OffscreenResult(Device& device, const CopyFootprint& footprint)
                : texture(Take(device.CreateTexture(kTarget))),
                  readback(Take(device.CreateReadbackBuffer(footprint.sizeBytes)))
            {
            }

            ReadbackRecord Copy(CommandList& list, BufferImageLayout layout) const
            {
                const auto image = texture.GetHandle();
                Check(list.Barrier(image, {ImageLayout::ColorAttachment, ImageLayout::CopySource,
                                           kColorWrite, kCopyRead}));
                const auto buffer = readback.GetHandle();
                const auto record = Take(list.CopyTextureToBuffer(image, buffer, layout));
                Check(list.Barrier(buffer, kCopyWrite, kHostRead));
                return record;
            }

            void Verify(Device& device, ReadbackRecord record, std::string_view label,
                        const std::array<std::array<uint8_t, 4>, 2>& colors) const
            {
                const auto pixels = Take(device.MapReadback(readback.GetHandle(), record));
                constexpr std::array<uint32_t, 2> kSampleX{5, 21};
                constexpr uint32_t kSampleY = 5;
                for (size_t index = 0; index < kSampleX.size(); ++index)
                {
                    const auto x = kSampleX[index];
                    const auto expected = std::as_bytes(std::span{colors[index]});
                    const auto actual = pixels.GetBytes().subspan(
                        kSampleY * pixels.GetLayout().rowPitchBytes + x * expected.size(),
                        expected.size());
                    const auto result = std::format(
                        "{} pixel ({},{}) = #{:02x}{:02x}{:02x}{:02x}", label, x, kSampleY,
                        std::to_integer<unsigned>(actual[0]), std::to_integer<unsigned>(actual[1]),
                        std::to_integer<unsigned>(actual[2]), std::to_integer<unsigned>(actual[3]));
                    Require(std::ranges::equal(actual, expected),
                            result + " did not match the expected color");
                    std::cout << result << '\n';
                }
            }

            OwnedTexture texture;
            OwnedBuffer readback;
        };
    }

    void CheckGeneratedVertices(Device& device, std::span<const std::byte> producer,
                                std::span<const std::byte> consumer)
    {
        const auto computeContainer = TakeShader(shader::ShaderContainer::Open(producer));
        const auto graphicsContainer = TakeShader(shader::ShaderContainer::Open(consumer));
        const auto strategy = device.GetBindlessInfo()->strategy;
        const bool vulkan = strategy == BindlessStrategy::VulkanMutableV1;
        const auto find = [&](const shader::ShaderContainer& container, shader::ShaderIdentity id,
                              uint64_t variant, shader::ShaderStage stage)
        {
            return TakeShader(container.FindEntry(
                id,
                {vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
                 vulkan ? shader::BindingStrategy::VulkanMutableV1
                        : shader::BindingStrategy::D3d12DirectV1,
                 variant, stage}));
        };
        const auto shader = [&](const shader::ShaderEntry& entry, ShaderStage stage, uint32_t push)
        {
            return PipelineShader{stage,
                                  vulkan ? ShaderProfile::VulkanSpirv16 : ShaderProfile::D3d12Sm66,
                                  strategy,
                                  entry.entryPoint,
                                  entry.bytecode,
                                  0,
                                  push};
        };
        const auto cs = find(computeContainer, {generate::kProgramId, generate::kLayoutSignature},
                             generate::kDefaultVariantId, shader::ShaderStage::Compute);
        constexpr shader::ShaderIdentity graphicsId{draw::kProgramId, draw::kLayoutSignature};
        const auto vs = find(graphicsContainer, graphicsId, draw::kDefaultVariantId,
                             shader::ShaderStage::Vertex);
        const auto fs = find(graphicsContainer, graphicsId, draw::kDefaultVariantId,
                             shader::ShaderStage::Fragment);
        const auto compute = Take(device.CreateComputePipeline(
            {shader(cs, ShaderStage::Compute, generate::kDefaultComputePushSizeBytes),
             cs.threadGroupSize}));
        const auto graphics = Take(device.CreateGraphicsPipeline(
            {shader(vs, ShaderStage::Vertex, draw::kDefaultVertexPushSizeBytes),
             shader(fs, ShaderStage::Fragment, draw::kDefaultFragmentPushSizeBytes)}));

        constexpr uint32_t kStride = sizeof(GeneratedVertex);
        constexpr uint64_t kBytes = kVertexCount * kStride;
        constexpr GeneratedVertex outside{{{2, 2, 0, 0}}};
        constexpr std::array initial{outside, outside, outside};
        const auto upload =
            Take(device.CreateBuffer({kBytes, MemoryUsage::Upload, BufferUsage::CopySource}));
        Check(device.WriteBuffer(upload.GetHandle(), 0, std::as_bytes(std::span{initial})));
        const auto vertices =
            Take(device.CreateBuffer({kBytes, MemoryUsage::GpuOnly,
                                      BufferUsage::CopyDestination | BufferUsage::ShaderReadWrite |
                                          BufferUsage::ShaderRead}));
        const auto buffer = vertices.GetHandle();
        const auto uav = Take(device.CreateStructuredBufferUav(buffer, {0, kBytes}, kStride));
        const auto srv = Take(device.CreateStructuredBufferSrv(buffer, {0, kBytes}, kStride));
        const auto uavIndex = Take(device.GetBindlessIndex(uav.GetHandle())).GetValue();
        const auto srvIndex = Take(device.GetBindlessIndex(srv.GetHandle())).GetValue();
        const std::array<DescriptorReference, 1> writes{uav.GetHandle()};
        const std::array<DescriptorReference, 1> reads{srv.GetHandle()};
        const GeneratedVerticesPush drawPush{.descriptorIndex = srvIndex};
        const BindingArguments drawBindings{.push = std::as_bytes(std::span{&drawPush, 1}),
                                            .descriptors = reads};

        const auto footprint = Take(device.GetCopyFootprint(kTarget));
        const BufferImageLayout layout{0, footprint.rowPitchBytes};
        const std::array targets{OffscreenResult(device, footprint),
                                 OffscreenResult(device, footprint)};
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        Check(list.CopyBuffer(upload.GetHandle(), buffer, {0, 0, kBytes}));
        Check(list.Barrier(buffer, kCopyWrite, kComputeWrite));
        for (uint32_t index = 0; index < targets.size(); ++index)
        {
            if (index != 0)
            {
                Check(list.Barrier(buffer, kVertexRead, kComputeWrite));
            }
            const GeneratedVerticesPush dispatchPush{.descriptorIndex = uavIndex,
                                                     .triangleIndex = index};
            Check(list.Dispatch(
                compute.GetHandle(),
                {.push = std::as_bytes(std::span{&dispatchPush, 1}), .descriptors = writes},
                {1, 1, 1}));
            Check(list.Barrier(buffer, kComputeWrite, kVertexRead));
            const auto target = targets[index].texture.GetHandle();
            Check(list.Barrier(
                target, {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
            Check(list.BeginRendering(target, {0, 0, 0, 1}));
            Check(list.Draw(graphics.GetHandle(), drawBindings, kDraw));
            Check(list.EndRendering());
        }
        const std::array records{targets[0].Copy(list, layout), targets[1].Copy(list, layout)};
        const auto point = Take(queue.Submit(std::move(list)));
        Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                    CompletionStatus::Completed,
                "generated vertices probe timed out");
        std::cout << "Dispatch A -> Draw A -> Dispatch B -> Draw B completed at graphics timeline "
                  << point.GetValue() << '\n';
        constexpr std::array<uint8_t, 4> red{255, 0, 0, 255};
        constexpr std::array<uint8_t, 4> cyan{0, 255, 255, 255};
        constexpr std::array<uint8_t, 4> black{0, 0, 0, 255};
        targets[0].Verify(device, records[0], "Draw A", {red, black});
        targets[1].Verify(device, records[1], "Draw B", {black, cyan});
    }
}
