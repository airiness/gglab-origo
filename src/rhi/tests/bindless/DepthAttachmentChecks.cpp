#include "BindlessRhiProbe.h"
#include "ContractTestSupport.h"
#include "RhiTestAccess.h"

#include <origo/core/Require.h>

#include <iostream>

namespace origo::rhi::test
{
    namespace
    {
        using detail::RhiTestAccess;
        using tests::Check;
        using tests::Take;

        constexpr uint32_t kExtent = 8;
        const TextureDesc kColor{kExtent, kExtent};
        const TextureDesc kDepth{kExtent, kExtent, TextureFormat::D32Float,
                                 TextureUsage::DepthAttachment};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr AccessScope kDepthReadWrite{PipelineStage::DepthTests,
                                              Access::DepthAttachmentReadWrite};
        constexpr AccessScope kDepthOrder{PipelineStage::DepthTests, Access::None};

        void Reject(const std::optional<RhiError>& error)
        {
            core::Require(error && error->kind == RhiErrorKind::InvalidUsage,
                          "invalid depth operation was accepted");
        }
    }

    void CheckDepthClear(Device& device)
    {
        core::Require(!device.GetBindlessInfo(), "depth clear requires a device without bindless");
        for (const auto usage : {TextureUsage::None, TextureUsage::ColorAttachment,
                                 TextureUsage::DepthAttachment | TextureUsage::ColorAttachment,
                                 TextureUsage::DepthAttachment | TextureUsage::CopySource,
                                 TextureUsage::DepthAttachment | TextureUsage::CopyDestination,
                                 TextureUsage::DepthAttachment | TextureUsage::Sampled})
        {
            auto bad = kDepth;
            bad.usage = usage;
            Reject(Take<RhiError>(device.CreateTexture(bad)));
        }
        auto bad = kColor;
        bad.usage = TextureUsage::DepthAttachment;
        Reject(Take<RhiError>(device.CreateTexture(bad)));
        Reject(Take<RhiError>(device.GetCopyFootprint(kDepth)));
        auto pipeline = GraphicsPipelineDesc{};
        pipeline.depthFormat = TextureFormat::D32Float;
        const auto rejectedPipeline = Take<RhiError>(device.CreateGraphicsPipeline(pipeline));
        core::Require(rejectedPipeline.kind == RhiErrorKind::InvalidUsage &&
                          rejectedPipeline.message == "bindless is not enabled",
                      "depth support bypassed the pipeline bindless requirement");

        const auto color = Take(device.CreateTexture(kColor));
        const auto depth = Take(device.CreateTexture(kDepth));
        const auto upload =
            Take(device.CreateBuffer({16, MemoryUsage::Upload, BufferUsage::CopySource}));
        const auto c = color.GetHandle();
        const auto z = depth.GetHandle();
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        const auto before = RhiTestAccess::GetRecordingState(queue);
        Reject(list.Barrier(z, {ImageLayout::DepthAttachment, ImageLayout::DepthAttachment,
                                kDepthOrder, kDepthReadWrite}));
        Reject(list.Barrier(c, {ImageLayout::Undefined, ImageLayout::DepthAttachment, kDepthOrder,
                                kDepthReadWrite}));
        Reject(list.Barrier(
            z, {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
        Reject(
            list.Barrier(upload.GetHandle(), kDepthOrder, {PipelineStage::Copy, Access::CopyRead}));
        Reject(list.Barrier(c, {ImageLayout::Undefined,
                                ImageLayout::ColorAttachment,
                                {PipelineStage::VertexShader, Access::None},
                                kColorWrite}));
        core::Require(RhiTestAccess::GetRecordingState(queue) == before,
                      "rejected barriers disturbed the batch");

        Check(list.Barrier(
            c, {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
        Check(list.Barrier(
            z, {ImageLayout::Undefined, ImageLayout::DepthAttachment, {}, kDepthReadWrite}));
        constexpr std::array<float, 4> black{0, 0, 0, 1};
        Check(list.BeginRendering(c, black, z));
        Check(list.EndRendering());
        const TextureTransition colorDependency{
            ImageLayout::ColorAttachment, ImageLayout::ColorAttachment, kColorWrite, kColorWrite};
        const TextureTransition depthDependency{ImageLayout::DepthAttachment,
                                                ImageLayout::DepthAttachment, kDepthReadWrite,
                                                kDepthReadWrite};
        Check(list.Barrier(c, colorDependency));
        Check(list.Barrier(z, depthDependency));
        Check(list.BeginRendering(c, black, z));
        Check(list.EndRendering());

        // A full write dependency precedes the discard's execution-only source scope.
        Check(list.Barrier(c, colorDependency));
        Check(list.Barrier(z, depthDependency));
        Check(list.Barrier(z, {ImageLayout::Undefined, ImageLayout::DepthAttachment, kDepthOrder,
                               kDepthReadWrite}));
        Check(list.BeginRendering(c, black, z));
        Check(list.EndRendering());
        const auto point = Take(queue.Submit(std::move(list)));
        core::Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                          CompletionStatus::Completed,
                      "D32 clear without bindless timed out");
        std::cout << "D32 clear, same-layout and discard barriers without bindless passed\n";
    }

    void CheckDepthAttachmentRollback(Device& device)
    {
        // Make one reusable texture slot available before testing the failed reservation.
        {
            const auto warmup = Take(device.CreateTexture(kDepth));
        }
        const auto baseline = RhiTestAccess::GetTextureRegistryState(device);
        const auto allocations = NativeAllocationTotals(device);
        ArmDepthViewFailure();
        const auto error = Take<RhiError>(device.CreateTexture(kDepth));
        core::Require(error.kind == RhiErrorKind::Backend && error.backendCode &&
                          error.operation == (GetProbeBackend() == BackendKind::Vulkan
                                                  ? "vkCreateImageView"
                                                  : "ID3D12Device::CreateDescriptorHeap"),
                      "D32 failure did not reach native attachment view allocation");
        core::Require(RhiTestAccess::GetTextureRegistryState(device) == baseline,
                      "D32 view allocation failure left a reserved slot or owner");
        core::Require(NativeAllocationTotals(device) == allocations,
                      "D32 view allocation failure leaked the native image allocation");
        std::cout << error.operation << " failed as planned. Allocator totals restored to "
                  << allocations.count << " allocations and " << allocations.bytes << " bytes\n";
        {
            const auto retry = Take(device.CreateTexture(kDepth));
            const auto live = RhiTestAccess::GetTextureRegistryState(device);
            core::Require(live.slots == baseline.slots && live.occupied == baseline.occupied + 1 &&
                              live.liveChildren == baseline.liveChildren + 1 &&
                              NativeAllocationTotals(device).count == allocations.count + 1,
                          "D32 retry did not reuse the released slot and allocate a new image");
        }
        core::Require(RhiTestAccess::GetTextureRegistryState(device) == baseline &&
                          NativeAllocationTotals(device) == allocations,
                      "D32 retry leaked an attachment");
        std::cout << "D32 attachment retry reused the slot and released its allocation\n";
    }
}
