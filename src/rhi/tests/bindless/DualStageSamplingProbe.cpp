#include "BindlessRhiProbe.h"
#include "BindlessProbeShared.h"
#include "DrawProbeSupport.h"

#include <BindlessProbe/DualStageSampling.h>

namespace origo::rhi::test
{
    namespace
    {
        using BindlessProbeAbi::SampledTextureIndices;
        using drawprobe::CheckPixel;
        using drawprobe::DescribeStage;
        using drawprobe::FindStage;
        using drawprobe::OffscreenResult;
        using drawprobe::Pixel;
        using drawprobe::ReadPixel;
        using drawprobe::TakeShader;
        using tests::Check;
        using tests::Require;
        using tests::Take;
        namespace ids = shader::ids::BindlessProbe::DualStageSampling;

        static_assert(ids::kDefaultVertexPassSizeBytes == 0 &&
                      ids::kDefaultFragmentPassSizeBytes == 0);
        static_assert(ids::kDefaultVertexPushSizeBytes == sizeof(SampledTextureIndices) &&
                      ids::kDefaultFragmentPushSizeBytes == sizeof(SampledTextureIndices));

        constexpr TextureDesc kSampledTexture{
            1, 1, TextureFormat::Rgba8Unorm, TextureUsage::Sampled | TextureUsage::CopyDestination};
        constexpr TextureDesc kColorTarget{32, 16};
        constexpr Pixel kBackground{0, 0, 0, 255};
        constexpr std::array kTexels{Pixel{0, 51, 0, 255}, Pixel{128, 102, 0, 255},
                                     Pixel{255, 204, 0, 255}};
        constexpr std::array<uint32_t, kTexels.size()> kSampleX{4, 12, 20};
        constexpr uint32_t kSampleY = 4;

        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kSampleRead{
            PipelineStage::VertexShader | PipelineStage::FragmentShader, Access::ShaderRead};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr TextureTransition kToSampled{
            ImageLayout::CopyDestination, ImageLayout::ShaderReadOnly, kCopyWrite, kSampleRead};

        OwnedGraphicsPipeline CreateSamplingPipeline(Device& device,
                                                     std::span<const std::byte> bytes)
        {
            const auto container = TakeShader(shader::ShaderContainer::Open(bytes));
            const auto strategy = device.GetBindlessInfo()->strategy;
            constexpr shader::ShaderIdentity identity{ids::kProgramId, ids::kLayoutSignature};
            const auto vertex = FindStage(container, identity, ids::kDefaultVariantId,
                                          shader::ShaderStage::Vertex, strategy);
            const auto fragment = FindStage(container, identity, ids::kDefaultVariantId,
                                            shader::ShaderStage::Fragment, strategy);
            return Take(device.CreateGraphicsPipeline({
                .vertex = DescribeStage(vertex, ShaderStage::Vertex, strategy,
                                        ids::kDefaultVertexPassSizeBytes,
                                        ids::kDefaultVertexPushSizeBytes),
                .fragment = DescribeStage(fragment, ShaderStage::Fragment, strategy,
                                          ids::kDefaultFragmentPassSizeBytes,
                                          ids::kDefaultFragmentPushSizeBytes),
            }));
        }

        enum class SubmissionMode
        {
            SameList,
            FourBatches
        };

        enum class Texel : uint32_t
        {
            Old,
            Sentinel,
            New
        };

        void VerifyImage(Device& device, const OffscreenResult& result,
                         const ReadbackRecord& record, std::string_view label, Texel visible)
        {
            const auto pixels = Take(device.MapReadback(result.readback.GetHandle(), record));
            const auto index = static_cast<size_t>(visible);
            const Pixel color{0, kTexels[index][1], 0, 255};
            for (size_t sample = 0; sample < kSampleX.size(); ++sample)
            {
                CheckPixel(pixels, label, kSampleX[sample], kSampleY,
                           sample == index ? color : kBackground);
            }

            const auto expected = std::as_bytes(std::span{color});
            const auto background = std::as_bytes(std::span{kBackground});
            for (uint32_t y = 0; y < kColorTarget.height; ++y)
            {
                for (uint32_t x = 0; x < kColorTarget.width; ++x)
                {
                    const auto pixel = ReadPixel(pixels, x, y);
                    Require(std::ranges::equal(pixel, expected) ||
                                std::ranges::equal(pixel, background),
                            "dual-stage sampling image contained an unexpected color");
                }
            }
        }

        void CheckSubmissions(Device& device, GraphicsPipelineHandle pipeline, SubmissionMode mode)
        {
            const bool split = mode == SubmissionMode::FourBatches;
            std::cout << (split ? "Dual-stage sampling four batches\n"
                                : "Dual-stage sampling same list\n");
            const auto staging = Take(device.CreateBuffer(
                {kTexels.size() * kViewAlignment, MemoryUsage::Upload, BufferUsage::CopySource}));
            for (size_t index = 0; index < kTexels.size(); ++index)
            {
                Check(device.WriteBuffer(staging.GetHandle(), index * kViewAlignment,
                                         std::as_bytes(std::span{kTexels[index]})));
            }
            const auto sampled = Take(device.CreateTexture(kSampledTexture));
            const auto image = sampled.GetHandle();
            const auto srv = Take(device.CreateSampledTextureView(image));
            const auto sampler = Take(device.GetBuiltinSampler(BuiltinSampler::PointClamp));
            const SampledTextureIndices push{
                Take(device.GetBindlessIndex(srv.GetHandle())).GetValue(),
                Take(device.GetBindlessIndex(sampler)).GetValue(), 0, 0};
            const std::array<DescriptorReference, 2> descriptors{srv.GetHandle(), sampler};
            const auto sampledFootprint = Take(device.GetCopyFootprint(kSampledTexture));
            const auto colorFootprint = Take(device.GetCopyFootprint(kColorTarget));
            const BufferImageLayout readbackLayout{0, colorFootprint.rowPitchBytes};
            const OffscreenResult oldResult(device, kColorTarget, colorFootprint);
            const OffscreenResult newResult(device, kColorTarget, colorFootprint);

            const auto copyTexel = [&](CommandList& list, Texel texel)
            {
                const auto offset = static_cast<uint32_t>(texel) * kViewAlignment;
                Check(list.CopyBufferToTexture(staging.GetHandle(), image,
                                               {offset, sampledFootprint.rowPitchBytes}));
            };
            const auto draw = [&](CommandList& list, TextureHandle target)
            {
                Check(list.Barrier(image, kToSampled));
                Check(list.Barrier(
                    target,
                    {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
                Check(list.BeginRendering(target, {0, 0, 0, 1}));
                Check(list.Draw(pipeline, {{}, std::as_bytes(std::span{&push, 1}), descriptors},
                                {.vertexCount = 3,
                                 .viewport = {0, 0, static_cast<float>(kColorTarget.width),
                                              static_cast<float>(kColorTarget.height)},
                                 .scissor = {0, 0, kColorTarget.width, kColorTarget.height}}));
                Check(list.EndRendering());
            };
            const auto recordA = [&](CommandList& list)
            {
                Check(list.Barrier(
                    image, {ImageLayout::Undefined, ImageLayout::CopyDestination, {}, kCopyWrite}));
                copyTexel(list, Texel::Old);
            };
            const auto recordB = [&](CommandList& list)
            { draw(list, oldResult.texture.GetHandle()); };
            const auto recordC = [&](CommandList& list)
            {
                Check(list.Barrier(image, {ImageLayout::ShaderReadOnly,
                                           ImageLayout::CopyDestination, kSampleRead, kCopyWrite}));
                copyTexel(list, Texel::Sentinel);
                Check(list.Barrier(image, {ImageLayout::CopyDestination,
                                           ImageLayout::CopyDestination, kCopyWrite, kCopyWrite}));
                copyTexel(list, Texel::New);
            };

            auto& queue = device.GetGraphicsQueue();
            const auto submitStage = [&](const auto& record)
            {
                auto list = Take(queue.Begin());
                record(list);
                return Take(queue.Submit(std::move(list))).GetValue();
            };
            std::array<uint64_t, 3> submitted{};
            if (split)
            {
                submitted = {submitStage(recordA), submitStage(recordB), submitStage(recordC)};
            }

            auto list = Take(queue.Begin());
            if (!split)
            {
                recordA(list);
                recordB(list);
                recordC(list);
            }
            // D keeps both readbacks after the last draw in either submission mode.
            draw(list, newResult.texture.GetHandle());
            const auto oldRecord = oldResult.Copy(list, readbackLayout);
            const auto newRecord = newResult.Copy(list, readbackLayout);
            const auto point = Take(queue.Submit(std::move(list)));
            if (split)
            {
                Require(submitted[1] == submitted[0] + 1 && submitted[2] == submitted[1] + 1 &&
                            point.GetValue() == submitted[2] + 1,
                        "expected four consecutive graphics submissions");
                std::cout << std::format("A/B/C/D submitted at {}/{}/{}/{}\n", submitted[0],
                                         submitted[1], submitted[2], point.GetValue());
            }
            Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                        CompletionStatus::Completed,
                    "dual-stage sampling probe timed out");

            VerifyImage(device, oldResult, oldRecord, split ? "Four batches B" : "Same list B",
                        Texel::Old);
            VerifyImage(device, newResult, newRecord, split ? "Four batches D" : "Same list D",
                        Texel::New);
        }
    }

    void CheckDualStageSampling(Device& device, std::span<const std::byte> bytes)
    {
        const auto pipeline = CreateSamplingPipeline(device, bytes);
        CheckSubmissions(device, pipeline.GetHandle(), SubmissionMode::SameList);
        CheckSubmissions(device, pipeline.GetHandle(), SubmissionMode::FourBatches);
    }
}
