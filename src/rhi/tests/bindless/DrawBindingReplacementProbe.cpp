#include "BindlessRhiProbe.h"
#include "BindlessProbeShared.h"
#include "DrawProbeSupport.h"
#include "RhiTestAccess.h"

#include <BindlessProbe/PipelineBindings.h>
#include <origo/core/Require.h>
#include <origo/rhi/Swapchain.h>

namespace origo::rhi::test
{
    namespace
    {
        using detail::ResourceState;
        using detail::RhiTestAccess;
        using drawprobe::CheckPixel;
        using drawprobe::DescribeStage;
        using drawprobe::FindStage;
        using drawprobe::OffscreenResult;
        using drawprobe::Pixel;
        using drawprobe::ReadPixel;
        using drawprobe::TakeShader;
        using tests::Check;
        using tests::Take;
        namespace ids = shader::ids::BindlessProbe::PipelineBindings;

        using TableHandle = DescriptorHandle<DescriptorKind::StructuredBufferSrv>;
        constexpr uint32_t kTableOffset = 2 * kPassSize;
        constexpr uint32_t kTableSize = sizeof(uint32_t);
        constexpr BufferRange kTableRange{kTableOffset, kTableSize};
        constexpr uint32_t kPassMarker = 17;
        constexpr uint32_t kUpdatedPassMarker = 129;
        constexpr BindlessProbeAbi::PushData kPush{0, 0, 33, 0};
        constexpr Pixel kFirstColor{17, 33, 65, 255};
        constexpr Pixel kSecondColor{17, 33, 113, 255};
        constexpr Pixel kSwizzledColor{113, 129, 33, 255};
        const TextureDesc kTarget{8, 8};
        constexpr std::array<float, 4> kClear{0, 0, 0, 1};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};

        static_assert(ids::kDefaultFragmentPassSizeBytes == sizeof(BindlessProbeAbi::PassData) &&
                      ids::kSwizzledFragmentPassSizeBytes == ids::kDefaultFragmentPassSizeBytes);
        static_assert(ids::kDefaultFragmentPushSizeBytes == sizeof(kPush) &&
                      ids::kSwizzledFragmentPushSizeBytes == ids::kDefaultFragmentPushSizeBytes);

        struct Table
        {
            Table(Device& device, uint32_t marker)
                : buffer(Take(device.CreateBuffer(
                      {kTableOffset + kTableSize, MemoryUsage::Dynamic,
                       BufferUsage::ConstantBuffer | BufferUsage::ShaderRead}))),
                  view(Take(device.CreateStructuredBufferSrv(buffer.GetHandle(), kTableRange,
                                                             kTableSize))),
                  handle(view.GetHandle()), index(Take(device.GetBindlessIndex(handle)).GetValue()),
                  descriptors{handle}
            {
                const BindlessProbeAbi::PassData pass{index, 0, kPassMarker, 0};
                const BindlessProbeAbi::PassData updated{index, 0, kUpdatedPassMarker, 0};
                Check(
                    device.WriteBuffer(buffer.GetHandle(), 0, std::as_bytes(std::span{&pass, 1})));
                Check(device.WriteBuffer(buffer.GetHandle(), kPassSize,
                                         std::as_bytes(std::span{&updated, 1})));
                Check(device.WriteBuffer(buffer.GetHandle(), kTableOffset,
                                         std::as_bytes(std::span{&marker, 1})));
            }

            BindingArguments Bindings(uint32_t passOffset = 0) const
            {
                return {PassConstants{buffer.GetHandle(), passOffset, kPassSize},
                        std::as_bytes(std::span{&kPush, 1}), descriptors};
            }

            void Reset()
            {
                buffer.Reset();
                view.Reset();
            }

            OwnedBuffer buffer;
            OwnedDescriptor<DescriptorKind::StructuredBufferSrv> view;
            TableHandle handle;
            uint32_t index;
            std::array<DescriptorReference, 1> descriptors;
        };

        struct TrackedDraw
        {
            TrackedDraw(Device& device, const Table& table, GraphicsPipelineHandle handle)
                : buffer(RhiTestAccess::GetBufferSlot(device, table.buffer.GetHandle())),
                  descriptor(RhiTestAccess::FindResourceDescriptor(device, table.index)),
                  pipeline(*RhiTestAccess::PipelineRegistry<GraphicsPipelineHandle>(
                                device.GetGraphicsQueue())
                                .Find(handle))
            {
                core::Require(descriptor && descriptor->buffer == &buffer,
                              "could not identify the recorded table descriptor");
            }

            void CheckUse(uint64_t lastUse, bool pending) const
            {
                const std::array<const detail::ResourceUse*, 3> uses{&buffer, descriptor,
                                                                     &pipeline};
                core::Require(std::ranges::all_of(uses,
                                                  [&](const auto* use)
                                                  {
                                                      return use->state ==
                                                                 ResourceState::Retiring &&
                                                             use->lastSubmittedUse == lastUse &&
                                                             use->pending == pending;
                                                  }) &&
                                  descriptor->buffer == &buffer && buffer.descriptorPins == 1 &&
                                  buffer.backend && pipeline.backend,
                              "retiring Draw bindings lost their recorded or submitted use");
            }

            void CheckReclaimed() const
            {
                core::Require(buffer.state == ResourceState::Vacant && !buffer.backend &&
                                  descriptor->state == ResourceState::Vacant &&
                                  !descriptor->buffer && pipeline.state == ResourceState::Vacant &&
                                  !pipeline.backend,
                              "a retired Draw binding was not reclaimed");
            }

            const detail::BufferSlot& buffer;
            const detail::DescriptorSlot* descriptor;
            const detail::GraphicsPipelineSlot& pipeline;
        };

        GraphicsPipelineDesc DescribePipeline(Device& device,
                                              const shader::ShaderContainer& container,
                                              uint64_t variant, TextureFormat format)
        {
            const auto strategy = device.GetBindlessInfo()->strategy;
            constexpr shader::ShaderIdentity identity{ids::kProgramId, ids::kLayoutSignature};
            const auto vertex =
                FindStage(container, identity, variant, shader::ShaderStage::Vertex, strategy);
            const auto fragment =
                FindStage(container, identity, variant, shader::ShaderStage::Fragment, strategy);
            return {.vertex = DescribeStage(vertex, ShaderStage::Vertex, strategy,
                                            ids::kDefaultVertexPassSizeBytes,
                                            ids::kDefaultVertexPushSizeBytes),
                    .fragment = DescribeStage(fragment, ShaderStage::Fragment, strategy,
                                              ids::kDefaultFragmentPassSizeBytes,
                                              ids::kDefaultFragmentPushSizeBytes),
                    .colorFormat = format};
        }

        constexpr DrawArguments FullDraw(Extent2D extent)
        {
            return {.vertexCount = 3,
                    .viewport = {0, 0, static_cast<float>(extent.width),
                                 static_cast<float>(extent.height)},
                    .scissor = {0, 0, extent.width, extent.height}};
        }

        const auto kOffscreenDraw = FullDraw({kTarget.width, kTarget.height});

        void BeginOffscreen(CommandList& list, const OffscreenResult& result)
        {
            const auto image = result.texture.GetHandle();
            Check(list.Barrier(
                image, {ImageLayout::Undefined, ImageLayout::ColorAttachment, {}, kColorWrite}));
            Check(list.BeginRendering(image, kClear));
        }

        ReadbackRecord RecordOffscreen(CommandList& list, const OffscreenResult& result,
                                       BufferImageLayout layout, GraphicsPipelineHandle pipeline,
                                       const BindingArguments& bindings)
        {
            BeginOffscreen(list, result);
            Check(list.Draw(pipeline, bindings, kOffscreenDraw));
            Check(list.EndRendering());
            return result.Copy(list, layout);
        }

        void RecordWindow(CommandList& list, const AcquiredImage& image, Extent2D extent,
                          GraphicsPipelineHandle pipeline, const BindingArguments& bindings)
        {
            constexpr AccessScope acquire{PipelineStage::ColorAttachmentOutput, Access::None};
            Check(list.Barrier(image, {ImageLayout::Undefined, ImageLayout::ColorAttachment,
                                       acquire, kColorWrite}));
            Check(list.BeginRendering(image, kClear));
            Check(list.Draw(pipeline, bindings, FullDraw(extent)));
            Check(list.EndRendering());
            Check(list.Barrier(
                image, {ImageLayout::ColorAttachment, ImageLayout::Present, kColorWrite, {}}));
        }

        void VerifyImage(Device& device, const OffscreenResult& target,
                         const ReadbackRecord& record, std::string_view label, const Pixel& color)
        {
            const auto pixels = Take(device.MapReadback(target.readback.GetHandle(), record));
            CheckPixel(pixels, label, 4, 4, color);
            const auto expected = std::as_bytes(std::span{color});
            for (uint32_t y = 0; y < kTarget.height; ++y)
            {
                for (uint32_t x = 0; x < kTarget.width; ++x)
                {
                    core::Require(std::ranges::equal(ReadPixel(pixels, x, y), expected),
                                  std::format("{} differed at ({},{})", label, x, y));
                }
            }
        }

        void Wait(Queue& queue, SyncPoint point)
        {
            core::Require(Take(queue.Wait(point, detail::kGraphicsWaitTimeoutNs)) ==
                              CompletionStatus::Completed,
                          "binding replacement probe timed out");
        }

        void Present(Swapchain& swapchain, PresentableImage&& image)
        {
            core::Require(Take(swapchain.Present(std::move(image))) != PresentStatus::OutOfDate,
                          "binding replacement probe window became out of date");
        }

        void CheckRecordedVersions(Device& device, GraphicsPipelineHandle regular,
                                   GraphicsPipelineHandle swizzled, const Table& tableA,
                                   const Table& tableB, const CopyFootprint& footprint)
        {
            const OffscreenResult targetA(device, kTarget, footprint);
            const OffscreenResult targetB(device, kTarget, footprint);
            const OffscreenResult targetC(device, kTarget, footprint);
            const BufferImageLayout layout{0, footprint.rowPitchBytes};
            auto& queue = device.GetGraphicsQueue();
            auto list = Take(queue.Begin());
            const auto a = RecordOffscreen(list, targetA, layout, regular, tableA.Bindings());
            const auto b = RecordOffscreen(list, targetB, layout, regular, tableB.Bindings());
            const auto c =
                RecordOffscreen(list, targetC, layout, swizzled, tableB.Bindings(kPassSize));
            Wait(queue, Take(queue.Submit(std::move(list))));
            VerifyImage(device, targetA, a, "A original pipeline, table A, pass 0", kFirstColor);
            VerifyImage(device, targetB, b, "B original pipeline, table B, pass 0", kSecondColor);
            VerifyImage(device, targetC, c, "C swizzled pipeline, table B, updated pass",
                        kSwizzledColor);
        }

        void RejectOldDraws(Queue& queue, CommandList& list, GraphicsPipelineHandle pipeline,
                            const BindingArguments& bindings, GraphicsPipelineHandle oldPipeline,
                            BufferHandle oldBuffer, TableHandle oldTable)
        {
            const auto recording = RhiTestAccess::GetRecordingState(queue);
            const auto reject = [&](auto error, std::string_view message)
            {
                core::Require(error && error->kind == RhiErrorKind::InvalidUsage &&
                                  error->message == message &&
                                  RhiTestAccess::GetRecordingState(queue) == recording,
                              std::format("old Draw handle did not fail atomically: {}", message));
            };
            reject(list.Draw(oldPipeline, bindings, kOffscreenDraw),
                   "graphics pipeline is not live on this device");
            auto stale = bindings;
            stale.constants->buffer = oldBuffer;
            reject(list.Draw(pipeline, stale, kOffscreenDraw),
                   "invalid pass constants buffer or range");
            const std::array<DescriptorReference, 1> descriptors{oldTable};
            stale = bindings;
            stale.descriptors = descriptors;
            reject(list.Draw(pipeline, stale, kOffscreenDraw),
                   "descriptor handle or resource is no longer live on this device");
            std::cout << "Retired pipeline, pass buffer, and descriptor rejected without recording "
                         "changes\n";
        }
    }

    void CheckDrawBindingReplacement(Device& device, Swapchain& swapchain,
                                     std::span<const std::byte> bytes)
    {
        const auto container = TakeShader(shader::ShaderContainer::Open(bytes));
        const auto regular =
            DescribePipeline(device, container, ids::kDefaultVariantId, kTarget.format);
        const auto swizzled =
            DescribePipeline(device, container, ids::kSwizzledVariantId, kTarget.format);
        const auto info = swapchain.GetInfo();
        auto& queue = device.GetGraphicsQueue();
        auto pipelineA = Take(device.CreateGraphicsPipeline(regular));
        const auto oldPipeline = pipelineA.GetHandle();
        ObservePipelineDestruction(queue, oldPipeline, {});
        const auto pipelineB = Take(device.CreateGraphicsPipeline(swizzled));
        auto discardPipelineDesc = regular;
        discardPipelineDesc.colorFormat = info.format;
        auto discardPipeline = Take(device.CreateGraphicsPipeline(discardPipelineDesc));
        auto replacementPipelineDesc = swizzled;
        replacementPipelineDesc.colorFormat = info.format;
        const auto replacementPipeline =
            Take(device.CreateGraphicsPipeline(replacementPipelineDesc));

        Table tableA(device, kFirstColor[2]);
        const Table tableB(device, kSecondColor[2]);
        Table discardedTable(device, 181);
        const auto oldBuffer = tableA.buffer.GetHandle();
        const auto oldTable = tableA.handle;
        const TrackedDraw retained(device, tableA, oldPipeline);
        const TrackedDraw discarded(device, discardedTable, discardPipeline.GetHandle());
        const auto footprint = Take(device.GetCopyFootprint(kTarget));
        const BufferImageLayout layout{0, footprint.rowPitchBytes};
        CheckRecordedVersions(device, oldPipeline, pipelineB.GetHandle(), tableA, tableB,
                              footprint);

        const OffscreenResult inFlight(device, kTarget, footprint);
        const OffscreenResult abandoned(device, kTarget, footprint);
        const OffscreenResult replacement(device, kTarget, footprint);
        auto image = Take(swapchain.Acquire(detail::kGraphicsWaitTimeoutNs));
        const auto imageIndex = image.GetImageIndex();
        const auto allocations = NativeAllocationTotals(device);
        auto gate = BlockQueue(device, inFlight.readback.GetHandle());
        auto submitted = Take(queue.Begin());
        const auto g = RecordOffscreen(submitted, inFlight, layout, oldPipeline, tableA.Bindings());
        const auto point = Take(queue.Submit(std::move(submitted)));

        auto pending = Take(queue.Begin());
        RecordWindow(pending, image, info.extent, discardPipeline.GetHandle(),
                     discardedTable.Bindings());
        BeginOffscreen(pending, abandoned);
        Check(pending.Draw(oldPipeline, tableA.Bindings(), kOffscreenDraw));
        const auto reservation = RhiTestAccess::GetRecordingState(queue).reservation;
        tableA.Reset();
        pipelineA.Reset();
        discardedTable.Reset();
        discardPipeline.Reset();
        core::Require(Take(queue.Query(point)) == CompletionStatus::Pending &&
                          NativePipelineDestructions()[0] == 0 &&
                          NativeAllocationTotals(device) == allocations,
                      "owner release reclaimed a recorded or submitted object");
        retained.CheckUse(point.GetValue(), true);
        discarded.CheckUse(0, true);
        const auto bindings = tableB.Bindings(kPassSize);
        RejectOldDraws(queue, pending, pipelineB.GetHandle(), bindings, oldPipeline, oldBuffer,
                       oldTable);
        Check(pending.EndRendering());
        const auto abandonedCopy = abandoned.Copy(pending, layout);

        auto cancel = swapchain.CancelAcquired(std::move(image), std::move(pending));
        if (const auto* failed = std::get_if<CancelNotEnqueued>(&cancel))
        {
            tests::CheckError(failed->error);
        }
        std::optional<ReturnedImage> returned;
        if (GetProbeBackend() == BackendKind::Vulkan)
        {
            returned.emplace(Take(std::move(cancel)));
            core::Require(returned->point.GetValue() == reservation,
                          "Vulkan return did not reuse the cancelled reservation");
        }
        else
        {
            Take<ReleasedImage>(std::move(cancel));
        }

        discarded.CheckReclaimed();
        retained.CheckUse(point.GetValue(), false);
        const auto afterCancel = NativeAllocationTotals(device);
        core::Require(afterCancel.count + 1 == allocations.count &&
                          NativePipelineDestructions()[0] == 0 &&
                          Take(queue.Query(point)) == CompletionStatus::Pending,
                      "cancellation reclaimed more than the cancelled-only table");
        core::Require(
            Take<RhiError>(device.MapReadback(abandoned.readback.GetHandle(), abandonedCopy))
                    .kind == RhiErrorKind::InvalidUsage,
            "cancelled Draw copy was published");
        const auto recycled = Take(
            device.CreateStructuredBufferSrv(tableB.buffer.GetHandle(), kTableRange, kTableSize));
        core::Require(Take(device.GetBindlessIndex(recycled.GetHandle())).GetValue() ==
                          discardedTable.index,
                      "cancelled-only descriptor did not become reusable");
        core::Require(Take<RhiError>(device.CreateStructuredBufferSrv(tableB.buffer.GetHandle(),
                                                                      kTableRange, kTableSize))
                              .kind == RhiErrorKind::OutOfDescriptors,
                      "a submitted descriptor was reissued while its point was pending");
        std::cout << (returned ? "Vulkan return submission " : "DXGI release of reservation ")
                  << reservation << ", retained use " << point.GetValue()
                  << " still pending, only cancelled descriptor " << discardedTable.index
                  << " reusable\n";

        gate->Release();
        Wait(queue, point);
        retained.CheckReclaimed();
        core::Require(NativePipelineDestructions()[0] == 1 &&
                          NativeAllocationTotals(device).count + 1 == afterCancel.count,
                      "retained native table and pipeline did not release at completion");
        VerifyImage(device, inFlight, g, "G submitted before cancellation", kFirstColor);
        const auto newView = Take(
            device.CreateStructuredBufferSrv(tableB.buffer.GetHandle(), kTableRange, kTableSize));
        core::Require(Take(device.GetBindlessIndex(newView.GetHandle())).GetValue() ==
                              tableA.index &&
                          newView.GetHandle() != oldTable &&
                          Take<RhiError>(device.GetBindlessIndex(oldTable)).kind ==
                              RhiErrorKind::InvalidUsage,
                      "completed slot did not reject its previous descriptor handle");
        std::cout << "Completion " << point.GetValue()
                  << ": native table allocation and pipeline released, descriptor " << tableA.index
                  << " reused with a new handle\n";

        if (returned)
        {
            Present(swapchain, std::move(returned->image));
            Wait(queue, returned->point);
        }
        auto reacquired = Take(swapchain.Acquire(detail::kGraphicsWaitTimeoutNs));
        core::Require(returned || reacquired.GetImageIndex() == imageIndex,
                      "DXGI advanced the back buffer on cancellation");
        auto next = Take(queue.Begin());
        const auto nextCopy =
            RecordOffscreen(next, replacement, layout, pipelineB.GetHandle(), bindings);
        RecordWindow(next, reacquired, info.extent, replacementPipeline.GetHandle(), bindings);
        auto frame = Take(queue.Submit(std::move(next), std::move(reacquired)));
        core::Require(frame.point.GetValue() ==
                          reservation + static_cast<uint64_t>(returned.has_value()),
                      "replacement frame used the wrong reservation");
        Present(swapchain, std::move(frame.image));
        Wait(queue, frame.point);
        VerifyImage(device, replacement, nextCopy, "Replacement list after reacquire",
                    kSwizzledColor);
        core::Require(
            Take<RhiError>(device.MapReadback(abandoned.readback.GetHandle(), abandonedCopy))
                    .kind == RhiErrorKind::InvalidUsage,
            "cancelled Draw copy became visible after the replacement frame");
        std::cout << "Replacement frame presented at " << frame.point.GetValue()
                  << ", cancelled readback unavailable\n";
    }
}
