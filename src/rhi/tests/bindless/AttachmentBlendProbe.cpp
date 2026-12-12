#include "BindlessRhiProbe.h"
#include "DrawProbeSupport.h"

#include <origo/core/Bytes.h>
#include <origo/core/Require.h>

#include <BindlessProbe/AttachmentBlend.h>

namespace origo::rhi::test
{
    namespace
    {
        namespace ids = shader::ids::BindlessProbe::AttachmentBlend;
        using drawprobe::CheckPixel;
        using drawprobe::OffscreenResult;
        using drawprobe::Pixel;
        using tests::Check;
        using tests::Take;

        const TextureDesc kTarget{8, 6};
        using BindlessProbeAbi::AttachmentBlendDraw;
        constexpr AttachmentBlendDraw kRedDraw{{{1.0f, 0.0f, 0.0f, 0.75f}}};
        constexpr AttachmentBlendDraw kGreenDraw{{{0.0f, 1.0f, 0.0f, 0.25f}}};
        constexpr Pixel kBackground{0, 0, 255, 51};
        constexpr Scissor kRedArea{1, 1, 5, 4};
        constexpr Scissor kGreenArea{3, 2, 4, 3};
        const Scissor kWhole{0, 0, kTarget.width, kTarget.height};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr AccessScope kColorReadWrite{PipelineStage::ColorAttachmentOutput,
                                              Access::ColorAttachmentReadWrite};
        constexpr AccessScope kDepth{PipelineStage::DepthTests, Access::DepthAttachmentReadWrite};
        constexpr AccessScope kCopyRead{PipelineStage::Copy, Access::CopyRead};
        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kHostRead{PipelineStage::Host, Access::HostRead};
        constexpr auto kColorLayout = ImageLayout::ColorAttachment;
        constexpr auto kCopyLayout = ImageLayout::CopySource;
        constexpr auto kDepthLayout = ImageLayout::DepthAttachment;
        constexpr uint64_t kWaitNs = 5'000'000'000;
        constexpr ColorAttachmentOps kClearBlue{.clearColor = {0.0f, 0.0f, 1.0f, 0.2f}};
        constexpr ColorAttachmentOps kLoad{.load = AttachmentLoadOp::Load};

        void Reject(const std::optional<RhiError>& error, const char* reason)
        {
            core::Require(error && error->kind == RhiErrorKind::InvalidUsage, reason);
        }

        void Draw(CommandList& list, GraphicsPipelineHandle pipeline, Scissor region,
                  const AttachmentBlendDraw& colorAndDepth)
        {
            Check(list.Draw(pipeline, {.push = core::Bytes(colorAndDepth)},
                            {.vertexCount = 3,
                             .viewport = {0, 0, static_cast<float>(kTarget.width),
                                          static_cast<float>(kTarget.height)},
                             .scissor = region}));
        }

        ReadbackRecord Copy(CommandList& list, const OffscreenResult& output,
                            CopyFootprint footprint, AccessScope source)
        {
            const auto texture = output.texture.GetHandle();
            const auto buffer = output.readback.GetHandle();
            Check(list.Barrier(texture, {kColorLayout, kCopyLayout, source, kCopyRead}));
            auto copied =
                Take(list.CopyTextureToBuffer(texture, buffer, {0, footprint.rowPitchBytes}));
            Check(list.Barrier(buffer, kCopyWrite, kHostRead));
            return copied;
        }

        bool Inside(Scissor area, uint32_t x, uint32_t y)
        {
            return x >= area.x && x < area.x + area.width && y >= area.y &&
                   y < area.y + area.height;
        }

        template <typename Expected>
        void Compare(Device& device, const OffscreenResult& output, const ReadbackRecord& record,
                     std::string_view label, Expected expected)
        {
            const auto pixels = Take(device.MapReadback(output.readback.GetHandle(), record));
            for (uint32_t y = 0; y < kTarget.height; ++y)
            {
                for (uint32_t x = 0; x < kTarget.width; ++x)
                {
                    const auto color = expected(x, y);
                    if (!std::ranges::equal(drawprobe::ReadPixel(pixels, x, y),
                                            std::as_bytes(std::span{color})))
                    {
                        CheckPixel(pixels, label, x, y, color);
                    }
                }
            }
            std::cout << label << ": " << kTarget.width * kTarget.height << " pixels match\n";
        }
    }

    void CheckAttachmentBlend(Device& device, std::span<const std::byte> bytes)
    {
        static_assert(ids::kDefaultVertexPassSizeBytes == 0 &&
                      ids::kDefaultFragmentPassSizeBytes == 0 &&
                      ids::kDefaultVertexPushSizeBytes == sizeof(kRedDraw) &&
                      ids::kDefaultFragmentPushSizeBytes == sizeof(kRedDraw));
        const auto container = drawprobe::TakeShader(shader::ShaderContainer::Open(bytes));
        const auto strategy = device.GetBindlessInfo()->strategy;
        constexpr shader::ShaderIdentity identity{ids::kProgramId, ids::kLayoutSignature};
        const auto vs = drawprobe::FindStage(container, identity, ids::kDefaultVariantId,
                                             shader::ShaderStage::Vertex, strategy);
        const auto ps = drawprobe::FindStage(container, identity, ids::kDefaultVariantId,
                                             shader::ShaderStage::Fragment, strategy);
        const auto pipeline = [&](ColorBlendMode mode, std::optional<TextureFormat> depth = {})
        {
            return Take(device.CreateGraphicsPipeline(
                {.vertex = drawprobe::DescribeStage(vs, ShaderStage::Vertex, strategy, 0,
                                                    ids::kDefaultVertexPushSizeBytes),
                 .fragment = drawprobe::DescribeStage(ps, ShaderStage::Fragment, strategy, 0,
                                                      ids::kDefaultFragmentPushSizeBytes),
                 .depthFormat = depth,
                 .colorBlend = mode}));
        };

        const auto blended = pipeline(ColorBlendMode::Alpha);
        const auto opaque = pipeline(ColorBlendMode::Opaque);
        const auto depthTest = pipeline(ColorBlendMode::Opaque, TextureFormat::D32Float);
        const auto footprint = Take(device.GetCopyFootprint(kTarget));
        const OffscreenResult blendResult(device, kTarget, footprint);
        const OffscreenResult discardResult(device, kTarget, footprint);
        const OffscreenResult depthResult(device, kTarget, footprint);
        const auto depth =
            Take(device.CreateTexture({kTarget.width, kTarget.height, TextureFormat::D32Float,
                                       TextureUsage::DepthAttachment}));
        const TextureAttachment blend{blendResult.texture.GetHandle(), {}};
        const TextureAttachment discarded{discardResult.texture.GetHandle(), {}};
        const TextureAttachment tested{depthResult.texture.GetHandle(), {}};
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());

        Reject(
            list.Barrier(blend.texture, {ImageLayout::Undefined,
                                         kColorLayout,
                                         {},
                                         {PipelineStage::Copy, Access::ColorAttachmentReadWrite}}),
            "accepted color attachment access at the Copy stage");
        Reject(list.Barrier(blendResult.readback.GetHandle(), {}, kColorReadWrite),
               "accepted a color attachment access on a buffer");
        Reject(
            list.BeginRendering(RenderingDesc{blend, {.store = static_cast<AttachmentStoreOp>(9)}}),
            "accepted an unknown color store operation");
        Check(list.Barrier(blend.texture, {ImageLayout::Undefined, kColorLayout, {}, kColorWrite}));
        Check(list.BeginRendering(RenderingDesc{blend, kClearBlue}));
        Check(list.EndRendering());
        Check(list.Barrier(blend.texture,
                           {kColorLayout, kColorLayout, kColorWrite, kColorReadWrite}));
        Check(list.BeginRendering(RenderingDesc{blend, kLoad}));
        Draw(list, blended.GetHandle(), kRedArea, kRedDraw);
        Check(list.EndRendering());
        Check(list.Barrier(blend.texture,
                           {kColorLayout, kColorLayout, kColorReadWrite, kColorReadWrite}));
        Check(list.BeginRendering(RenderingDesc{blend, kLoad}));
        Draw(list, blended.GetHandle(), kGreenArea, kGreenDraw);
        Check(list.EndRendering());
        const auto blendRead = Copy(list, blendResult, footprint, kColorReadWrite);

        Check(list.Barrier(discarded.texture,
                           {ImageLayout::Undefined, kColorLayout, {}, kColorWrite}));
        Check(list.BeginRendering(RenderingDesc{
            discarded, {.load = AttachmentLoadOp::Discard, .store = AttachmentStoreOp::Discard}}));
        Draw(list, opaque.GetHandle(), kWhole, kRedDraw);
        Check(list.EndRendering());
        Check(list.Barrier(discarded.texture,
                           {kColorLayout, kColorLayout, kColorWrite, kColorWrite}));
        Check(list.BeginRendering(RenderingDesc{discarded, kClearBlue}));
        Check(list.EndRendering());
        const auto discardRead = Copy(list, discardResult, footprint, kColorWrite);

        const auto depthHandle = depth.GetHandle();
        Check(
            list.Barrier(tested.texture, {ImageLayout::Undefined, kColorLayout, {}, kColorWrite}));
        Check(list.Barrier(depthHandle, {ImageLayout::Undefined, kDepthLayout, {}, kDepth}));
        const DepthAttachment depthClear{{depthHandle, {}}};
        Check(list.BeginRendering(RenderingDesc{tested, kClearBlue, depthClear}));
        Draw(list, depthTest.GetHandle(), kRedArea, kRedDraw);
        Check(list.EndRendering());
        Check(list.Barrier(tested.texture, {kColorLayout, kColorLayout, kColorWrite, kColorWrite}));
        Check(list.Barrier(depthHandle, {kDepthLayout, kDepthLayout, kDepth, kDepth}));
        const DepthAttachment depthLoad{
            {depthHandle, {}}, AttachmentLoadOp::Load, AttachmentStoreOp::Discard};
        Check(list.BeginRendering(RenderingDesc{tested, kClearBlue, depthLoad}));
        Draw(list, depthTest.GetHandle(), kWhole, kGreenDraw);
        Check(list.EndRendering());
        const auto depthRead = Copy(list, depthResult, footprint, kColorWrite);

        auto submitted = Take(queue.Submit(std::move(list)));
        core::Require(Take(queue.Wait(submitted, kWaitNs)) == CompletionStatus::Completed,
                      "attachment probe timed out");
        Compare(device, blendResult, blendRead, "RGBA8 background, single layers, and overlap",
                [](uint32_t x, uint32_t y)
                {
                    if (Inside(kRedArea, x, y))
                    {
                        return Inside(kGreenArea, x, y) ? Pixel{57, 170, 28, 232}
                                                        : Pixel{170, 0, 85, 187};
                    }
                    return Inside(kGreenArea, x, y) ? Pixel{0, 170, 85, 187} : kBackground;
                });
        Compare(device, discardResult, discardRead, "Clear/store after discarded contents",
                [](uint32_t, uint32_t) { return kBackground; });
        Compare(device, depthResult, depthRead, "D32 load keeps nearer depth",
                [](uint32_t x, uint32_t y)
                { return Inside(kRedArea, x, y) ? kBackground : Pixel{0, 255, 0, 170}; });

        auto cancelled = Take(queue.Begin());
        Check(cancelled.Barrier(blend.texture,
                                {kCopyLayout, kColorLayout, kCopyRead, kColorReadWrite}));
        Check(cancelled.BeginRendering(RenderingDesc{blend, kLoad}));
        static_cast<void>(Take(queue.Cancel(std::move(cancelled))));
        auto fresh = Take(queue.Begin());
        static_cast<void>(Take(queue.Cancel(std::move(fresh))));
        std::cout << "Cancelled open rendering interval and reused command storage\n";
    }
}
