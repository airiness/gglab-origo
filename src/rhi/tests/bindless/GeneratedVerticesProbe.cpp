#include "BindlessRhiProbe.h"
#include "BindlessProbeShared.h"
#include "DrawProbeSupport.h"

#include <origo/core/Require.h>

#include <BindlessProbe/DrawGeneratedVertices.h>
#include <BindlessProbe/GenerateVertices.h>
#include <vector>

namespace origo::rhi::test
{
    namespace
    {
        using BindlessProbeAbi::GeneratedVertex;
        using BindlessProbeAbi::GeneratedVerticesPush;
        using drawprobe::CheckPixel;
        using drawprobe::DescribeStage;
        using drawprobe::FindStage;
        using drawprobe::OffscreenResult;
        using drawprobe::Pixel;
        using drawprobe::TakeShader;
        using tests::Check;
        using tests::Take;
        namespace generate = shader::ids::BindlessProbe::GenerateVertices;
        namespace draw = shader::ids::BindlessProbe::DrawGeneratedVertices;

        static_assert(sizeof(GeneratedVertex) == 16);
        static_assert(generate::kDefaultComputePushSizeBytes == sizeof(GeneratedVerticesPush) &&
                      draw::kDefaultVertexPushSizeBytes == sizeof(GeneratedVerticesPush));

        constexpr uint32_t kVertexCount = 3;
        constexpr uint32_t kWidth = 32;
        constexpr uint32_t kHeight = 16;
        const TextureDesc kTarget{kWidth, kHeight};
        constexpr DrawArguments kDraw{.vertexCount = kVertexCount,
                                      .viewport = {0, 0, kWidth, kHeight},
                                      .scissor = {0, 0, kWidth, kHeight}};
        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kComputeWrite{PipelineStage::ComputeShader, Access::ShaderReadWrite};
        constexpr AccessScope kVertexRead{PipelineStage::VertexShader, Access::ShaderRead};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr Pixel kRed{255, 0, 0, 255};
        constexpr Pixel kBlack{0, 0, 0, 255};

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
                {.vertex = DescribeStage(vs, ShaderStage::Vertex, strategy, 0,
                                         draw::kDefaultVertexPushSizeBytes),
                 .fragment = DescribeStage(fs, ShaderStage::Fragment, strategy, 0,
                                           draw::kDefaultFragmentPushSizeBytes),
                 .cullMode = cull}));
        }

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
            device.CreateComputePipeline({DescribeStage(cs, ShaderStage::Compute, strategy, 0,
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
        const std::array targets{OffscreenResult(device, kTarget, footprint),
                                 OffscreenResult(device, kTarget, footprint)};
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
        core::Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                          CompletionStatus::Completed,
                      "generated vertices probe timed out");
        std::cout << "Dispatch A -> Draw A -> Dispatch B -> Draw B completed at graphics timeline "
                  << point.GetValue() << '\n';
        constexpr Pixel cyan{0, 255, 255, 255};
        {
            const auto first =
                Take(device.MapReadback(targets[0].readback.GetHandle(), records[0]));
            CheckPixel(first, "Draw A", 5, 5, kRed);
            CheckPixel(first, "Draw A", 21, 5, kBlack);
        }
        const auto second = Take(device.MapReadback(targets[1].readback.GetHandle(), records[1]));
        CheckPixel(second, "Draw B", 5, 5, kBlack);
        CheckPixel(second, "Draw B", 21, 5, cyan);
    }

    void CheckVertexPulling(Device& device, std::span<const std::byte> bytes)
    {
        constexpr uint32_t kExtent = 32;
        const TextureDesc kColorTarget{kExtent, kExtent};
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
        const std::array targets{OffscreenResult(device, kColorTarget, footprint),
                                 OffscreenResult(device, kColorTarget, footprint),
                                 OffscreenResult(device, kColorTarget, footprint),
                                 OffscreenResult(device, kColorTarget, footprint)};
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
        core::Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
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
                        core::Require(x >= clip.x && x < clip.x + clip.width && y >= clip.y &&
                                          y < clip.y + clip.height,
                                      "vertex pulling produced coverage outside the scissor");
                        ++coverage[index];
                    }
                    else
                    {
                        core::Require(std::ranges::equal(pixel, black),
                                      "vertex pulling produced an unexpected color");
                    }
                }
            }
            std::cout << raster.label << " covered pixels: " << coverage[index] << '\n';
        }
        const auto [forwardCoverage, reversedCoverage, scissoredCoverage, movedCoverage] = coverage;
        core::Require(reversedCoverage == 0 && scissoredCoverage > 0 &&
                          scissoredCoverage < forwardCoverage && movedCoverage == forwardCoverage,
                      "vertex pulling coverage did not match culling, clipping or translation");
    }
}
