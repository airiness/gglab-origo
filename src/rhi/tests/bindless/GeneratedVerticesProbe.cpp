#include "BindlessRhiProbe.h"
#include "BindlessProbeShared.h"
#include "ContractTestSupport.h"

#include <BindlessProbe/DrawGeneratedVertices.h>
#include <BindlessProbe/GenerateVertices.h>
#include <origo/shader/ShaderContainer.h>

#include <iostream>
#include <vector>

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
        using Pixel = std::array<uint8_t, 4>;
        constexpr Pixel kRed{255, 0, 0, 255};
        constexpr Pixel kBlack{0, 0, 0, 255};

        template <typename T> T TakeShader(std::variant<T, shader::ContainerError> result)
        {
            if (const auto* error = std::get_if<shader::ContainerError>(&result))
            {
                throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
            }
            return std::get<T>(std::move(result));
        }

        shader::ShaderEntry FindStage(const shader::ShaderContainer& container,
                                      shader::ShaderIdentity identity, uint64_t variant,
                                      shader::ShaderStage stage, BindlessStrategy strategy)
        {
            const bool vulkan = strategy == BindlessStrategy::VulkanMutableV1;
            return TakeShader(container.FindEntry(
                identity,
                {vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
                 vulkan ? shader::BindingStrategy::VulkanMutableV1
                        : shader::BindingStrategy::D3d12DirectV1,
                 variant, stage}));
        }

        PipelineShader DescribeStage(const shader::ShaderEntry& entry, ShaderStage stage,
                                     BindlessStrategy strategy, uint32_t pushBytes)
        {
            return {stage,
                    strategy == BindlessStrategy::VulkanMutableV1 ? ShaderProfile::VulkanSpirv16
                                                                  : ShaderProfile::D3d12Sm66,
                    strategy,
                    entry.entryPoint,
                    entry.bytecode,
                    0,
                    pushBytes};
        }

        OwnedGraphicsPipeline CreatePullingPipeline(Device& device,
                                                    std::span<const std::byte> bytes, CullMode cull)
        {
            const auto container = TakeShader(shader::ShaderContainer::Open(bytes));
            const auto strategy = device.GetBindlessInfo()->strategy;
            constexpr shader::ShaderIdentity identity{draw::kProgramId, draw::kLayoutSignature};
            const auto vs = FindStage(container, identity, draw::kDefaultVariantId,
                                      shader::ShaderStage::Vertex, strategy);
            const auto fs = FindStage(container, identity, draw::kDefaultVariantId,
                                      shader::ShaderStage::Fragment, strategy);
            return Take(device.CreateGraphicsPipeline(
                {.vertex = DescribeStage(vs, ShaderStage::Vertex, strategy,
                                         draw::kDefaultVertexPushSizeBytes),
                 .fragment = DescribeStage(fs, ShaderStage::Fragment, strategy,
                                           draw::kDefaultFragmentPushSizeBytes),
                 .cullMode = cull}));
        }

        void CheckPixel(const ReadbackBufferMapping& pixels, std::string_view label, uint32_t x,
                        uint32_t y, const Pixel& color)
        {
            const auto expected = std::as_bytes(std::span{color});
            const auto actual = pixels.GetBytes().subspan(
                y * pixels.GetLayout().rowPitchBytes + x * expected.size(), expected.size());
            const auto result = std::format(
                "{} pixel ({},{}) = #{:02x}{:02x}{:02x}{:02x}", label, x, y,
                std::to_integer<unsigned>(actual[0]), std::to_integer<unsigned>(actual[1]),
                std::to_integer<unsigned>(actual[2]), std::to_integer<unsigned>(actual[3]));
            Require(std::ranges::equal(actual, expected),
                    result + " did not match the expected color");
            std::cout << result << '\n';
        }

        struct OffscreenResult
        {
            OffscreenResult(Device& device, const CopyFootprint& footprint,
                            const TextureDesc& target = kTarget)
                : texture(Take(device.CreateTexture(target))),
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
                        const std::array<Pixel, 2>& colors) const
            {
                const auto pixels = Take(device.MapReadback(readback.GetHandle(), record));
                constexpr std::array<uint32_t, 2> kSampleX{5, 21};
                constexpr uint32_t kSampleY = 5;
                for (size_t index = 0; index < kSampleX.size(); ++index)
                {
                    CheckPixel(pixels, label, kSampleX[index], kSampleY, colors[index]);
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
        const auto strategy = device.GetBindlessInfo()->strategy;
        const auto cs =
            FindStage(computeContainer, {generate::kProgramId, generate::kLayoutSignature},
                      generate::kDefaultVariantId, shader::ShaderStage::Compute, strategy);
        const auto compute = Take(
            device.CreateComputePipeline({DescribeStage(cs, ShaderStage::Compute, strategy,
                                                        generate::kDefaultComputePushSizeBytes),
                                          cs.threadGroupSize}));
        const auto graphics = CreatePullingPipeline(device, consumer, CullMode::None);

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
        constexpr Pixel cyan{0, 255, 255, 255};
        targets[0].Verify(device, records[0], "Draw A", {kRed, kBlack});
        targets[1].Verify(device, records[1], "Draw B", {kBlack, cyan});
    }

    void CheckVertexPulling(Device& device, std::span<const std::byte> bytes)
    {
        constexpr uint32_t kExtent = 32;
        constexpr TextureDesc kColorTarget{kExtent, kExtent};
        constexpr Scissor kFullScissor{0, 0, kExtent, kExtent};
        constexpr Scissor kLocalScissor{8, 4, 8, 12};
        constexpr std::array forward{GeneratedVertex{{{-0.75f, 0.75f, 1, 0}}},
                                     GeneratedVertex{{{-0.75f, -0.25f, 1, 0}}},
                                     GeneratedVertex{{{0.25f, 0.75f, 1, 0}}}};
        constexpr std::array reversed{forward[0], forward[2], forward[1]};
        auto moved = forward;
        for (auto& vertex : moved)
        {
            vertex.positionAndColor.components[0] += 0.625f;
        }
        const std::array uploads{forward, reversed, moved};
        constexpr uint64_t kTriangleBytes = sizeof(forward);
        constexpr uint64_t kForwardOffset = 0;
        constexpr uint64_t kReversedOffset = kTriangleBytes;
        constexpr uint64_t kMovedOffset = 2 * kTriangleBytes;
        constexpr std::array<std::array<uint32_t, 2>, 5> kSamples{
            {{7, 7}, {7, 25}, {10, 8}, {16, 5}, {22, 7}}};
        struct RasterCase
        {
            std::string_view label;
            uint64_t uploadOffset;
            Scissor scissor;
            std::array<bool, kSamples.size()> covered;
        };
        constexpr std::array cases{
            RasterCase{"Forward", kForwardOffset, kFullScissor, {true, false, true, true, false}},
            RasterCase{
                "Reversed", kReversedOffset, kFullScissor, {false, false, false, false, false}},
            RasterCase{
                "Scissored", kForwardOffset, kLocalScissor, {false, false, true, false, false}},
            RasterCase{"Moved", kMovedOffset, kFullScissor, {false, false, false, true, true}}};

        const auto pipeline = CreatePullingPipeline(device, bytes, CullMode::Back);
        const auto staging = Take(
            device.CreateBuffer({sizeof(uploads), MemoryUsage::Upload, BufferUsage::CopySource}));
        Check(device.WriteBuffer(staging.GetHandle(), 0, std::as_bytes(std::span{uploads})));
        const auto vertices =
            Take(device.CreateBuffer({kTriangleBytes, MemoryUsage::GpuOnly,
                                      BufferUsage::CopyDestination | BufferUsage::ShaderRead}));
        const auto buffer = vertices.GetHandle();
        const auto srv = Take(
            device.CreateStructuredBufferSrv(buffer, {0, kTriangleBytes}, sizeof(GeneratedVertex)));
        const GeneratedVerticesPush push{
            .descriptorIndex = Take(device.GetBindlessIndex(srv.GetHandle())).GetValue()};
        const std::array<DescriptorReference, 1> reads{srv.GetHandle()};
        const BindingArguments bindings{.push = std::as_bytes(std::span{&push, 1}),
                                        .descriptors = reads};

        const auto footprint = Take(device.GetCopyFootprint(kColorTarget));
        const BufferImageLayout layout{0, footprint.rowPitchBytes};
        const std::array targets{OffscreenResult(device, footprint, kColorTarget),
                                 OffscreenResult(device, footprint, kColorTarget),
                                 OffscreenResult(device, footprint, kColorTarget),
                                 OffscreenResult(device, footprint, kColorTarget)};
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        std::vector<ReadbackRecord> records;
        records.reserve(cases.size());
        for (size_t index = 0; index < cases.size(); ++index)
        {
            const auto& raster = cases[index];
            if (index != 0)
            {
                Check(list.Barrier(buffer, kVertexRead, kCopyWrite));
            }
            Check(list.CopyBuffer(staging.GetHandle(), buffer,
                                  {raster.uploadOffset, 0, kTriangleBytes}));
            Check(list.Barrier(buffer, kCopyWrite, kVertexRead));
            const auto target = targets[index].texture.GetHandle();
            Check(list.Barrier(
                target, {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
            Check(list.BeginRendering(target, {0, 0, 0, 1}));
            Check(list.Draw(pipeline.GetHandle(), bindings,
                            {.vertexCount = kVertexCount,
                             .viewport = {0, 0, kExtent, kExtent},
                             .scissor = raster.scissor}));
            Check(list.EndRendering());
            records.push_back(targets[index].Copy(list, layout));
        }
        const auto point = Take(queue.Submit(std::move(list)));
        Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                    CompletionStatus::Completed,
                "vertex pulling probe timed out");
        std::array<size_t, cases.size()> coverage{};
        for (size_t index = 0; index < cases.size(); ++index)
        {
            const auto& raster = cases[index];
            const auto pixels =
                Take(device.MapReadback(targets[index].readback.GetHandle(), records[index]));
            for (size_t sample = 0; sample < kSamples.size(); ++sample)
            {
                const auto [x, y] = kSamples[sample];
                CheckPixel(pixels, raster.label, x, y, raster.covered[sample] ? kRed : kBlack);
            }
            const auto red = std::as_bytes(std::span{kRed});
            const auto black = std::as_bytes(std::span{kBlack});
            const auto& clip = raster.scissor;
            for (uint32_t y = 0; y < kExtent; ++y)
            {
                const auto row = pixels.GetBytes().subspan(y * pixels.GetLayout().rowPitchBytes);
                for (uint32_t x = 0; x < kExtent; ++x)
                {
                    const auto pixel = row.subspan(x * red.size(), red.size());
                    const bool covered = std::ranges::equal(pixel, red);
                    if (covered)
                    {
                        Require(x >= clip.x && x < clip.x + clip.width && y >= clip.y &&
                                    y < clip.y + clip.height,
                                "vertex pulling produced coverage outside the scissor");
                        ++coverage[index];
                    }
                    else
                    {
                        Require(std::ranges::equal(pixel, black),
                                "vertex pulling produced an unexpected color");
                    }
                }
            }
            std::cout << raster.label << " covered pixels: " << coverage[index] << '\n';
        }
        const auto [forwardCoverage, reversedCoverage, scissoredCoverage, movedCoverage] = coverage;
        Require(reversedCoverage == 0 && scissoredCoverage > 0 &&
                    scissoredCoverage < forwardCoverage && movedCoverage == forwardCoverage,
                "vertex pulling coverage did not match culling, clipping or translation");
    }
}
