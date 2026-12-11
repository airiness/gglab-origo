#include "BindlessRhiProbe.h"
#include "BindlessProbeShared.h"
#include "DrawProbeSupport.h"

#include <origo/core/Require.h>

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
        using tests::Take;
        namespace ids = shader::ids::BindlessProbe::DualStageSampling;

        static_assert(ids::kDefaultVertexPassSizeBytes == 0 &&
                      ids::kDefaultFragmentPassSizeBytes == 0);
        static_assert(ids::kDefaultVertexPushSizeBytes == sizeof(SampledTextureIndices) &&
                      ids::kDefaultFragmentPushSizeBytes == sizeof(SampledTextureIndices));

        const TextureDesc kSampledTexture{1, 1, TextureFormat::Rgba8Unorm,
                                          TextureUsage::Sampled | TextureUsage::CopyDestination};
        const TextureDesc kColorTarget{32, 16};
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
                    core::Require(std::ranges::equal(pixel, expected) ||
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
                core::Require(submitted[1] == submitted[0] + 1 &&
                                  submitted[2] == submitted[1] + 1 &&
                                  point.GetValue() == submitted[2] + 1,
                              "expected four consecutive graphics submissions");
                std::cout << std::format("A/B/C/D submitted at {}/{}/{}/{}\n", submitted[0],
                                         submitted[1], submitted[2], point.GetValue());
            }
            core::Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                              CompletionStatus::Completed,
                          "dual-stage sampling probe timed out");

            VerifyImage(device, oldResult, oldRecord, split ? "Four batches B" : "Same list B",
                        Texel::Old);
            VerifyImage(device, newResult, newRecord, split ? "Four batches D" : "Same list D",
                        Texel::New);
        }

        constexpr AccessScope kCopyRead{PipelineStage::Copy, Access::CopyRead};
        constexpr AccessScope kHostRead{PipelineStage::Host, Access::HostRead};
        constexpr TextureTransition kToColor{
            ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite};
        constexpr TextureTransition kColorToCopy{ImageLayout::ColorAttachment,
                                                 ImageLayout::CopySource, kColorWrite, kCopyRead};

        template <typename Result> void Reject(Result&& result, const char* message)
        {
            if constexpr (std::is_same_v<std::remove_cvref_t<Result>, std::optional<RhiError>>)
            {
                core::Require(result && result->kind == RhiErrorKind::InvalidUsage, message);
            }
            else
            {
                const auto* error = std::get_if<RhiError>(&result);
                core::Require(error && error->kind == RhiErrorKind::InvalidUsage, message);
            }
        }

        void CheckSubresourceTransfers(Device& device)
        {
            constexpr auto usage = TextureUsage::ColorAttachment | TextureUsage::CopySource |
                                   TextureUsage::CopyDestination | TextureUsage::Sampled;
            const TextureDesc desc{5, 3, TextureFormat::Rgba8Unorm, usage, {}, 2, 2};
            const TextureDesc depthDesc{
                5, 3, TextureFormat::D32Float, TextureUsage::DepthAttachment, {}, 2, 2};
            constexpr std::array selections{TextureSubresource{0, 0}, TextureSubresource{1, 0},
                                            TextureSubresource{0, 1}, TextureSubresource{1, 1}};
            constexpr std::array clears{
                std::array{1.0f, 0.0f, 0.0f, 1.0f}, std::array{0.0f, 1.0f, 0.0f, 1.0f},
                std::array{0.0f, 0.0f, 1.0f, 1.0f}, std::array{1.0f, 1.0f, 0.0f, 1.0f}};
            constexpr std::array expected{Pixel{255, 0, 0, 255}, Pixel{0, 255, 0, 255},
                                          Pixel{0, 0, 255, 255}, Pixel{255, 0, 255, 255}};
            constexpr auto replaced = selections.back();
            constexpr TextureSubresourceRange replacedRange{1, 1, 1, 1};
            constexpr TextureSubresource outOfBounds{2, 0};
            auto invalid = desc;
            invalid.mipCount = 4;
            Reject(device.CreateTexture(invalid), "accepted a mip chain larger than its extent");
            Reject(device.GetCopyFootprint(desc, outOfBounds), "accepted an invalid footprint mip");

            const auto texture = Take(device.CreateTexture(desc));
            const auto image = texture.GetHandle();
            const auto depth = Take(device.CreateTexture(depthDesc));
            Reject(device.CreateSampledTextureView(image, 0, {}), "sampled an array texture");

            const auto stagingFootprint = Take(device.GetCopyFootprint(desc, replaced));
            const auto staging = Take(device.CreateBuffer(
                {stagingFootprint.sizeBytes, MemoryUsage::Upload, BufferUsage::CopySource}));
            const std::array texels{expected.back(), expected.back()};
            Check(device.WriteBuffer(staging.GetHandle(), 0, std::as_bytes(std::span{texels})));
            const BufferImageLayout stagingLayout{0, stagingFootprint.rowPitchBytes};

            auto& queue = device.GetGraphicsQueue();
            auto list = Take(queue.Begin());
            Reject(list.Barrier(image, {0, 2, 1, 2}, kToColor), "accepted an invalid layer range");
            Reject(list.Barrier(image, {0, 0, 0, 1}, kToColor), "accepted an empty mip range");
            Reject(list.BeginRendering(TextureAttachment{image, outOfBounds}, {}),
                   "accepted an invalid attachment mip");
            Check(list.Barrier(image, kToColor));
            Check(list.Barrier(depth.GetHandle(), replacedRange,
                               {ImageLayout::Undefined,
                                ImageLayout::DepthAttachment,
                                {},
                                {PipelineStage::DepthTests, Access::DepthAttachmentReadWrite}}));
            for (size_t i = 0; i < selections.size(); ++i)
            {
                const auto attachment = TextureAttachment{image, selections[i]};
                if (selections[i] == replaced)
                {
                    Reject(list.BeginRendering(attachment, clears[i],
                                               TextureAttachment{depth.GetHandle(), {0, 1}}),
                           "accepted a depth attachment with a different mip extent");
                    Check(list.BeginRendering(attachment, clears[i],
                                              TextureAttachment{depth.GetHandle(), replaced}));
                }
                else
                {
                    Check(list.BeginRendering(attachment, clears[i]));
                }
                Check(list.EndRendering());
            }
            Check(list.Barrier(image, replacedRange,
                               {ImageLayout::ColorAttachment, ImageLayout::CopyDestination,
                                kColorWrite, kCopyWrite}));
            Reject(list.Barrier(image, kColorToCopy),
                   "accepted a whole barrier with mixed layouts");
            Reject(list.CopyBufferToTexture(staging.GetHandle(), image, outOfBounds, stagingLayout),
                   "accepted an invalid upload mip");
            Reject(list.CopyBufferToTexture(staging.GetHandle(), image, {1, 0}, stagingLayout),
                   "accepted a copy to a neighboring color attachment");
            Check(list.CopyBufferToTexture(staging.GetHandle(), image, replaced, stagingLayout));
            Check(list.Barrier(image, {0, 2, 0, 1}, kColorToCopy));
            Check(list.Barrier(image, {0, 1, 1, 1}, kColorToCopy));
            Check(list.Barrier(
                image, replacedRange,
                {ImageLayout::CopyDestination, ImageLayout::CopySource, kCopyWrite, kCopyRead}));

            std::array<OwnedBuffer, selections.size()> readbacks;
            std::vector<ReadbackRecord> records;
            for (size_t i = 0; i < selections.size(); ++i)
            {
                const auto footprint = Take(device.GetCopyFootprint(desc, selections[i]));
                readbacks[i] = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
                const BufferImageLayout layout{0, footprint.rowPitchBytes};
                const auto buffer = readbacks[i].GetHandle();
                Reject(list.CopyTextureToBuffer(image, {0, 2}, buffer, layout),
                       "accepted an invalid readback layer");
                records.push_back(
                    Take(list.CopyTextureToBuffer(image, selections[i], buffer, layout)));
                Check(list.Barrier(buffer, kCopyWrite, kHostRead));
            }
            core::Require(Take(queue.Wait(Take(queue.Submit(std::move(list))),
                                          detail::kGraphicsWaitTimeoutNs)) ==
                              CompletionStatus::Completed,
                          "subresource transfer timed out");
            for (size_t i = 0; i < selections.size(); ++i)
            {
                const auto pixels = Take(device.MapReadback(readbacks[i].GetHandle(), records[i]));
                const auto copy = pixels.GetTextureCopy();
                const auto extent = selections[i].mip ? Extent2D{2, 1} : Extent2D{5, 3};
                core::Require(copy && copy->subresource == selections[i] &&
                                  copy->extent == extent && copy->texture.mipCount == 2 &&
                                  copy->texture.layerCount == 2,
                              "incorrect readback subresource metadata");
                for (uint32_t y = 0; y < extent.height; ++y)
                {
                    for (uint32_t x = 0; x < extent.width; ++x)
                    {
                        core::Require(std::ranges::equal(ReadPixel(pixels, x, y),
                                                         std::as_bytes(std::span{expected[i]})),
                                      "subresource readback had an unexpected pixel");
                    }
                }
                std::cout << std::format("Isolated mip {}, layer {}: {} x {} verified\n",
                                         selections[i].mip, selections[i].layer, extent.width,
                                         extent.height);
            }
        }

        void CheckSubresourceSampling(Device& device, GraphicsPipelineHandle pipeline)
        {
            auto desc = kColorTarget;
            desc.usage = desc.usage | TextureUsage::Sampled;
            desc.mipCount = 2;
            const auto footprint = Take(device.GetCopyFootprint(desc));
            const OffscreenResult result(device, desc, footprint);
            const auto image = result.texture.GetHandle();
            auto alias = Take(device.CreateSampledTextureView(image));
            Reject(device.CreateSampledTextureView(image, 2, {}),
                   "accepted an invalid sampled mip");
            const auto sampler = Take(device.GetBuiltinSampler(BuiltinSampler::PointClamp));
            const auto samplerIndex = Take(device.GetBindlessIndex(sampler)).GetValue();
            const auto draw = [&](CommandList& list, auto view)
            {
                const SampledTextureIndices push{Take(device.GetBindlessIndex(view)).GetValue(),
                                                 samplerIndex, 0, 0};
                const std::array<DescriptorReference, 2> descriptors{view, sampler};
                return list.Draw(pipeline, {{}, std::as_bytes(std::span{&push, 1}), descriptors},
                                 {.vertexCount = 3,
                                  .viewport = {0, 0, static_cast<float>(desc.width),
                                               static_cast<float>(desc.height)},
                                  .scissor = {0, 0, desc.width, desc.height}});
            };

            auto& queue = device.GetGraphicsQueue();
            auto list = Take(queue.Begin());
            constexpr TextureSubresourceRange sampledRange{1, 1, 0, 1};
            Check(list.Barrier(image, sampledRange, kToColor));
            Check(list.BeginRendering(TextureAttachment{image, {1, 0}}, {0, 1, 0, 1}));
            Check(list.EndRendering());
            Check(list.Barrier(image, sampledRange,
                               {ImageLayout::ColorAttachment, ImageLayout::ShaderReadOnly,
                                kColorWrite, kSampleRead}));
            Check(list.Barrier(image, TextureSubresourceRange{}, kToColor));
            Check(list.BeginRendering(TextureAttachment{image, {}}, {0, 0, 0, 1}));
            Reject(draw(list, alias.GetHandle()), "draw accepted the active mip as a sampled view");
            alias.Reset();
            const auto input = Take(device.CreateSampledTextureView(image, 1, {}));
            Check(draw(list, input.GetHandle()));
            Check(list.EndRendering());

            Check(list.Barrier(image, TextureSubresourceRange{}, kColorToCopy));
            const auto buffer = result.readback.GetHandle();
            const auto record = Take(list.CopyTextureToBuffer(image, TextureSubresource{}, buffer,
                                                              {0, footprint.rowPitchBytes}));
            Check(list.Barrier(buffer, kCopyWrite, kHostRead));
            core::Require(Take(queue.Wait(Take(queue.Submit(std::move(list))),
                                          detail::kGraphicsWaitTimeoutNs)) ==
                              CompletionStatus::Completed,
                          "subresource draw timed out");
            const auto pixels = Take(device.MapReadback(buffer, record));
            CheckPixel(pixels, "Mip 1 sampled into mip 0", kSampleX.front(), kSampleY,
                       {0, 255, 0, 255});
            CheckPixel(pixels, "Mip 0 exterior", kSampleX.back(), kSampleY, kBackground);
        }
    }

    void CheckDualStageSampling(Device& device, std::span<const std::byte> bytes)
    {
        const auto pipeline = CreateSamplingPipeline(device, bytes);
        CheckSubmissions(device, pipeline.GetHandle(), SubmissionMode::SameList);
        CheckSubmissions(device, pipeline.GetHandle(), SubmissionMode::FourBatches);
        CheckSubresourceTransfers(device);
        CheckSubresourceSampling(device, pipeline.GetHandle());
    }
}
