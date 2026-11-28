#include "BindlessRhiProbe.h"
#include "ContractTestSupport.h"

#include <BindlessProbe/DrawVertexCounts.h>
#include <origo/shader/ShaderContainer.h>

#include <iostream>

namespace origo::rhi::test
{
    namespace
    {
        using tests::Check;
        using tests::Require;
        using tests::Take;
        namespace ids = shader::ids::BindlessProbe::DrawVertexCounts;

        constexpr uint32_t kExtent = 16;
        constexpr uint32_t kVertexCounts = 5;
        constexpr uint32_t kVerticesPerTriangle = 3;
        constexpr TextureDesc kTarget{kExtent, kExtent};
        constexpr std::array<uint8_t, 4> kBackground{0, 0, 0, 255};
        constexpr std::array<uint8_t, 4> kTriangle{0, 255, 0, 255};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr AccessScope kCopyRead{PipelineStage::Copy, Access::CopyRead};
        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kHostRead{PipelineStage::Host, Access::HostRead};

        OwnedGraphicsPipeline LoadPipeline(Device& device, std::span<const std::byte> bytes)
        {
            const auto opened = shader::ShaderContainer::Open(bytes);
            if (const auto* error = std::get_if<shader::ContainerError>(&opened))
            {
                throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
            }
            const auto& container = std::get<shader::ShaderContainer>(opened);
            const auto strategy = device.GetBindlessInfo()->strategy;
            const bool vulkan = strategy == BindlessStrategy::VulkanMutableV1;
            const auto entry = [&](shader::ShaderStage stage)
            {
                const auto found =
                    container.FindEntry({ids::kProgramId, ids::kLayoutSignature},
                                        {vulkan ? shader::TargetProfile::VulkanSpirv16
                                                : shader::TargetProfile::D3d12Sm66,
                                         vulkan ? shader::BindingStrategy::VulkanMutableV1
                                                : shader::BindingStrategy::D3d12DirectV1,
                                         ids::kDefaultVariantId, stage});
                if (const auto* error = std::get_if<shader::ContainerError>(&found))
                {
                    throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
                }
                return std::get<shader::ShaderEntry>(found);
            };
            const auto stage = [&](const shader::ShaderEntry& input, ShaderStage kind,
                                   uint32_t pass, uint32_t push)
            {
                return PipelineShader{kind,
                                      vulkan ? ShaderProfile::VulkanSpirv16
                                             : ShaderProfile::D3d12Sm66,
                                      strategy,
                                      input.entryPoint,
                                      input.bytecode,
                                      pass,
                                      push};
            };
            const auto vs = entry(shader::ShaderStage::Vertex);
            const auto fs = entry(shader::ShaderStage::Fragment);
            return Take(device.CreateGraphicsPipeline(
                {stage(vs, ShaderStage::Vertex, ids::kDefaultVertexPassSizeBytes,
                       ids::kDefaultVertexPushSizeBytes),
                 stage(fs, ShaderStage::Fragment, ids::kDefaultFragmentPassSizeBytes,
                       ids::kDefaultFragmentPushSizeBytes)}));
        }

        bool InsideTriangle(uint32_t x, uint32_t y)
        {
            // Match the shader's right triangle in target coordinates. Its diagonal goes
            // through no pixel center because the horizontal leg is odd and the vertical leg even.
            constexpr uint32_t kOrigin = 2;
            constexpr uint32_t kWidth = 9;
            constexpr uint32_t kHeight = 8;
            if (x < kOrigin || y < kOrigin)
            {
                return false;
            }
            const auto dx = 2 * (x - kOrigin) + 1;
            const auto dy = 2 * (y - kOrigin) + 1;
            return dx * kHeight + dy * kWidth < 2 * kWidth * kHeight;
        }

        void CheckPixels(const ReadbackBufferMapping& mapping, uint32_t vertexCount)
        {
            size_t trianglePixels = 0;
            const size_t rowPitch = mapping.GetLayout().rowPitchBytes;
            for (uint32_t y = 0; y < kExtent; ++y)
            {
                for (uint32_t x = 0; x < kExtent; ++x)
                {
                    const bool inside = vertexCount >= kVerticesPerTriangle && InsideTriangle(x, y);
                    const auto& expected = inside ? kTriangle : kBackground;
                    const auto pixel = mapping.GetBytes().subspan(
                        y * rowPitch + x * expected.size(), expected.size());
                    if (!std::ranges::equal(pixel, std::as_bytes(std::span{expected})))
                    {
                        throw std::runtime_error(
                            std::format("Draw({}) pixel ({},{}) did not match the triangle mask",
                                        vertexCount, x, y));
                    }
                    trianglePixels += inside;
                }
            }
            std::cout << "Draw(" << vertexCount << ") readback: " << trianglePixels
                      << " triangle texels, " << kExtent * kExtent - trianglePixels
                      << " background texels\n";
        }
    }

    void CheckDrawVertexCounts(Device& device, std::span<const std::byte> bytes)
    {
        const auto pipeline = LoadPipeline(device, bytes);
        const auto target = Take(device.CreateTexture(kTarget));
        const auto footprint = Take(device.GetCopyFootprint(kTarget));
        const auto image = target.GetHandle();
        std::array<OwnedBuffer, kVertexCounts> readbacks;
        for (auto& readback : readbacks)
        {
            readback = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
        }

        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        std::vector<ReadbackRecord> records;
        records.reserve(readbacks.size());
        auto before = ImageLayout::Undefined;
        AccessScope source{};
        for (uint32_t index = 0; index < kVertexCounts; ++index)
        {
            const DrawArguments draw{.vertexCount = index + 1,
                                     .viewport = {0, 0, kExtent, kExtent},
                                     .scissor = {0, 0, kExtent, kExtent}};
            Check(list.Barrier(image, {before, ImageLayout::ColorAttachment, source, kColorWrite}));
            Check(list.BeginRendering(image, {0, 0, 0, 1}));
            Check(list.Draw(pipeline.GetHandle(), {}, draw));
            Check(list.EndRendering());
            Check(list.Barrier(image, {ImageLayout::ColorAttachment, ImageLayout::CopySource,
                                       kColorWrite, kCopyRead}));
            const auto buffer = readbacks[index].GetHandle();
            records.push_back(
                Take(list.CopyTextureToBuffer(image, buffer, {0, footprint.rowPitchBytes})));
            Check(list.Barrier(buffer, kCopyWrite, kHostRead));
            before = ImageLayout::CopySource;
            source = kCopyRead;
        }
        const auto submitted = Take(queue.Submit(std::move(list)));
        Require(Take(queue.Wait(submitted, detail::kGraphicsWaitTimeoutNs)) ==
                    CompletionStatus::Completed,
                "vertex count probe timed out");
        for (uint32_t index = 0; index < kVertexCounts; ++index)
        {
            const auto mapping =
                Take(device.MapReadback(readbacks[index].GetHandle(), records[index]));
            CheckPixels(mapping, index + 1);
        }
    }
}
