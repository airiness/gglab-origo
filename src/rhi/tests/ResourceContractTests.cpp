#include "ContractTestSupport.h"
#include "ResourceRegistry.h"

#include <origo/core/Platform.h>
#if ORIGO_PLATFORM(WINDOWS)
#include <origo/rhi/test/AllocationCounter.h>
#endif
#include <origo/core/Require.h>

#include <limits>
#include <vector>

namespace origo::rhi::detail
{
    struct ResourceRegistryAccess
    {
        static void SetLastGeneration(ResourceRegistry<TextureHandle, TextureSlot>& registry,
                                      uint32_t index)
        {
            registry.At(index).generation = std::numeric_limits<uint64_t>::max();
        }
    };
}

namespace origo::rhi::tests
{
    namespace
    {
        static_assert(std::is_trivially_copyable_v<BufferHandle>);
        static_assert(std::is_trivially_copyable_v<TextureHandle>);
        static_assert(!std::is_convertible_v<BufferHandle, TextureHandle>);
        static_assert(!std::is_convertible_v<TextureHandle, BufferHandle>);
        static_assert(std::is_move_assignable_v<OwnedBuffer> &&
                      !std::is_copy_constructible_v<OwnedBuffer>);
        static_assert(std::is_move_assignable_v<OwnedTexture> &&
                      !std::is_copy_constructible_v<OwnedTexture>);

        const TextureDesc kTarget{4, 4};
        constexpr AccessScope kCopyRead{PipelineStage::Copy, Access::CopyRead};
        constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
        constexpr AccessScope kHostRead{PipelineStage::Host, Access::HostRead};
        constexpr TextureTransition kToColor{
            ImageLayout::Undefined,
            ImageLayout::ColorAttachment,
            {},
            {PipelineStage::ColorAttachmentOutput, Access::ColorAttachmentWrite}};

        template <typename... Results>
        void RequireUsage(const std::variant<Results...>& result, const char* message)
        {
            const auto* error = std::get_if<RhiError>(&result);
            core::Require(error && error->kind == RhiErrorKind::InvalidUsage, message);
        }

        void RequireUsage(const std::optional<RhiError>& error, const char* message)
        {
            core::Require(error && error->kind == RhiErrorKind::InvalidUsage, message);
        }

        void CheckGenerationExhaustion()
        {
            detail::ResourceRegistry<TextureHandle, detail::TextureSlot> registry(1);
            const auto index = registry.Reserve();
            registry.Discard(index);
            core::Require(registry.Reserve() == index,
                          "discarded slot was not returned to the table");
            const auto stale = registry.Publish(index, {});
            registry.Retire(stale);
            registry.Collect(0);
            core::Require(registry.Reserve() == index, "completed slot was not reused");
            detail::ResourceRegistryAccess::SetLastGeneration(registry, index);
            const auto last = registry.Publish(index, {});
            core::Require(!registry.Find(stale) && registry.Find(last),
                          "reissued slot accepted its previous generation");
            registry.Retire(last);
            registry.Collect(0);
            core::Require(!registry.Find(last) && registry.Reserve() != index,
                          "the exhausted slot was reused");
        }

        void CheckIdentity()
        {
            CheckGenerationExhaustion();
            fake::Gpu gpu;
            fake::Gpu otherGpu;
            const RhiError creationFailed{"create texture view", "allocation failed"};
            gpu.Plan(Operation::CreateTexture, 1, creationFailed);
            gpu.Plan(Operation::CreateBuffer, 1, creationFailed);
            {
                auto instance = fake::CreateInstance(gpu);
                auto otherInstance = fake::CreateInstance(otherGpu);
                auto device = CreateDevice(instance);
                auto otherDevice = CreateDevice(otherInstance);
                RequireError(Take<RhiError>(device.CreateTexture(kTarget)), creationFailed);
                RequireError(Take<RhiError>(device.CreateReadbackBuffer(64)), creationFailed);
                core::Require(!gpu.live.textures && !gpu.live.buffers,
                              "failed creation left a live payload");
                auto owner = Take(device.CreateTexture(kTarget));
                auto replaced = Take(device.CreateTexture(kTarget));
                const auto first = owner.GetHandle();
                const auto dropped = replaced.GetHandle();
                auto moved = std::move(device);
                core::Require(Take(moved.GetTextureDesc(first)).width == kTarget.width,
                              "moving a device invalidated its handle");
                replaced = std::move(owner);
                core::Require(owner.GetHandle() == TextureHandle{} &&
                                  replaced.GetHandle() == first && gpu.live.textures == 1,
                              "move assignment did not transfer exactly one ownership");
                auto* same = &replaced;
                replaced = std::move(*same);
                core::Require(replaced.GetHandle() == first, "self-move changed ownership");
                RequireUsage(moved.GetTextureDesc(dropped), "a retired handle was queried");
                RequireUsage(moved.GetTextureDesc({}), "an empty handle was queried");
                RequireUsage(otherDevice.GetTextureDesc(first), "a foreign handle was queried");
                auto list = Take(otherDevice.GetGraphicsQueue().Begin());
                RequireUsage(list.Barrier(first, kToColor), "a foreign handle was recorded");
                core::Require(!otherGpu.CountCalls(Operation::RecordResource),
                              "foreign validation reached the backend");
                Take(otherDevice.GetGraphicsQueue().Cancel(std::move(list)));
                RequireUsage(std::move(moved).Shutdown(), "shutdown accepted a live owner");
                replaced.Reset();
                replaced.Reset();
                Check(std::move(moved).Shutdown());

                auto replacement = CreateDevice(instance);
                auto fresh = Take(replacement.CreateTexture(kTarget));
                RequireUsage(replacement.GetTextureDesc(first),
                             "a new device on the same adapter accepted the old handle");
                core::Require(Take(replacement.GetTextureDesc(fresh.GetHandle())).height ==
                                  kTarget.height,
                              "the new device could not use its own resource");
                fresh.Reset();
                Check(std::move(replacement).Shutdown());
                Check(std::move(otherDevice).Shutdown());
            }
            RequireClean(gpu);
            RequireClean(otherGpu);
        }

        void CheckRetirement()
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                auto texture = Take(device.CreateTexture(kTarget));
                const auto handle = texture.GetHandle();
                auto first = Take(queue.Begin());
                Check(first.Barrier(handle, kToColor));
                const auto firstPoint = Take(queue.Submit(std::move(first)));
                auto second = Take(queue.Begin());
                Check(second.Barrier(handle, kToColor));
                texture.Reset();
                RequireUsage(second.Barrier(handle, kToColor),
                             "a retired handle still recorded in its original batch");
                core::Require(gpu.CountCalls(Operation::RecordResource) == 2,
                              "retired validation reached the backend");
                const auto secondPoint = Take(queue.Submit(std::move(second)));
                gpu.Complete(firstPoint.GetValue());
                core::Require(Take(queue.Query(firstPoint)) == CompletionStatus::Completed &&
                                  gpu.live.textures == 1,
                              "completing the first submission retired the second one's texture");
                gpu.Complete(secondPoint.GetValue());
                core::Require(Take(queue.Query(secondPoint)) == CompletionStatus::Completed &&
                                  !gpu.live.textures,
                              "the texture was not retired at the last submitted point");

                auto replacement = Take(device.CreateTexture(kTarget));
                auto discarded = Take(queue.Begin());
                RequireUsage(discarded.Barrier(handle, kToColor),
                             "old handle accepted after slot reuse");
                Check(discarded.Barrier(replacement.GetHandle(), kToColor));
                replacement.Reset();
                const auto beforeCancel = gpu.calls.size();
                core::Require(!Take(queue.Cancel(std::move(discarded))),
                              "cancel published a point");
                core::Require(
                    !gpu.live.textures && gpu.calls.size() == beforeCancel + 2 &&
                        gpu.calls[beforeCancel].operation == Operation::Reset &&
                        gpu.calls[beforeCancel + 1].operation == Operation::DestroyResource,
                    "cancel did not discard native commands before retiring their texture");
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }

        enum class BatchSettlement
        {
            Submit,
            Cancel
        };

        void CheckRegistryGrowth(BatchSettlement settlement)
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                auto desc = kTarget;
                desc.debugName = "Texture recorded before registry growth";
                auto texture = Take(device.CreateTexture(desc));
                const auto footprint = Take(device.GetCopyFootprint(desc, 32));
                const BufferImageLayout layout{footprint.offsetAlignment, footprint.rowPitchBytes};
                const auto size = layout.offsetBytes + footprint.sizeBytes;
                auto readback = Take(device.CreateReadbackBuffer(size));
                const auto target = texture.GetHandle();
                const auto result = readback.GetHandle();

                auto initialize = Take(queue.Begin());
                Check(initialize.Barrier(target, kToColor));
                Check(initialize.BeginRendering(target, {1.0f, 0.0f, 0.0f, 1.0f}));
                Check(initialize.EndRendering());
                const auto initialized = Take(queue.Submit(std::move(initialize)));
                gpu.Complete(initialized.GetValue());
                core::Require(Take(queue.Query(initialized)) == CompletionStatus::Completed,
                              "texture initialization did not complete");

                constexpr TextureTransition kToCopySource{ImageLayout::ColorAttachment,
                                                          ImageLayout::CopySource,
                                                          kToColor.destination, kCopyRead};
                auto pending = Take(queue.Begin());
                Check(pending.Barrier(target, kToCopySource));
                const auto record = Take(pending.CopyTextureToBuffer(target, result, layout));
                Check(pending.Barrier(result, kCopyWrite, kHostRead));

                // Keep the new resources alive so both registries grow instead of reusing slots.
                constexpr size_t kGrowthCount = 512;
                std::vector<OwnedTexture> grownTextures;
                std::vector<OwnedBuffer> grownBuffers;
                grownTextures.reserve(kGrowthCount);
                grownBuffers.reserve(kGrowthCount);
                for (size_t i = 0; i < kGrowthCount; ++i)
                {
                    grownTextures.push_back(Take(device.CreateTexture(kTarget)));
                    grownBuffers.push_back(Take(device.CreateReadbackBuffer(size)));
                }
                RequireUsage(pending.Barrier(target, kToCopySource),
                             "registry growth lost the pending layout");

                if (settlement == BatchSettlement::Submit)
                {
                    texture.Reset();
                    RequireUsage(device.GetTextureDesc(target), "retired texture remained live");
                    core::Require(gpu.live.textures == kGrowthCount + 1,
                                  "the pending batch did not protect the retired texture");
                    const auto point = Take(queue.Submit(std::move(pending)));
                    core::Require(Take(queue.Query(point)) == CompletionStatus::Pending &&
                                      gpu.live.textures == kGrowthCount + 1,
                                  "submit retired the texture before GPU completion");
                    RequireUsage(device.MapReadback(result, record),
                                 "in-flight readback was mapped after registry growth");
                    gpu.Complete(point.GetValue());
                    core::Require(Take(queue.Query(point)) == CompletionStatus::Completed &&
                                      gpu.live.textures == kGrowthCount,
                                  "GPU completion did not reclaim the retired texture");
                    const auto mapping = Take(device.MapReadback(result, record));
                    const auto copy = mapping.GetTextureCopy();
                    core::Require(mapping.GetOffsetBytes() == layout.offsetBytes &&
                                      mapping.GetBytes().size() == footprint.sizeBytes && copy &&
                                      copy->layout.rowPitchBytes == layout.rowPitchBytes &&
                                      copy->texture.debugName == desc.debugName,
                                  "registry growth corrupted readback metadata");
                }
                else
                {
                    core::Require(!Take(queue.Cancel(std::move(pending))),
                                  "cancelled batch published a sync point");
                    RequireError(Take<RhiError>(device.MapReadback(result, record)),
                                 {"map readback",
                                  "record is not this buffer's current copy",
                                  {},
                                  RhiErrorKind::InvalidUsage});
                    auto next = Take(queue.Begin());
                    // The cancelled transition must not replace the submitted color layout.
                    Check(next.Barrier(target, kToCopySource));
                    Take(queue.Cancel(std::move(next)));
                }

                texture.Reset();
                readback.Reset();
                core::Require(gpu.live.textures == kGrowthCount && gpu.live.buffers == kGrowthCount,
                              "settlement did not release the old slots after registry growth");
                grownTextures.clear();
                grownBuffers.clear();
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }

        void CheckDescriptions()
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateDevice(instance);
                constexpr uint64_t kBufferSize = 64;
                constexpr auto kCopyBoth = BufferUsage::CopySource | BufferUsage::CopyDestination;
                constexpr auto kUnknownBufferUsage = static_cast<BufferUsage>(1u << 31);
                const BufferDesc invalidBuffers[] = {
                    {0, MemoryUsage::GpuOnly, BufferUsage::CopySource},
                    {std::numeric_limits<uint64_t>::max(), MemoryUsage::GpuOnly, kCopyBoth},
                    {kBufferSize, MemoryUsage::GpuOnly, BufferUsage::None},
                    {kBufferSize, MemoryUsage::GpuOnly,
                     BufferUsage::CopySource | kUnknownBufferUsage},
                    {kBufferSize, MemoryUsage::Upload, kCopyBoth},
                    {kBufferSize, MemoryUsage::Upload, BufferUsage::CopyDestination},
                    {kBufferSize, MemoryUsage::Readback, BufferUsage::CopySource},
                    {kBufferSize, MemoryUsage::Readback, kCopyBoth},
                    {kBufferSize, MemoryUsage::Dynamic, BufferUsage::CopyDestination},
                    {kBufferSize, MemoryUsage::Dynamic, kCopyBoth},
                    {kBufferSize, static_cast<MemoryUsage>(-1), BufferUsage::CopySource},
                };
                for (const auto& desc : invalidBuffers)
                {
                    RequireUsage(device.CreateBuffer(desc), "an unsupported buffer was accepted");
                }
                for (auto usage : {TextureUsage::None, TextureUsage::ColorAttachment |
                                                           static_cast<TextureUsage>(1u << 31)})
                {
                    auto desc = kTarget;
                    desc.usage = usage;
                    RequireUsage(device.CreateTexture(desc), "an unsupported texture was accepted");
                }
                auto badExtent = kTarget;
                badExtent.width = 0;
                RequireUsage(device.CreateTexture(badExtent), "an empty texture was accepted");
                badExtent.width = std::numeric_limits<uint32_t>::max();
                RequireUsage(device.CreateTexture(badExtent), "an oversized texture was accepted");
                RequireUsage(device.GetCopyFootprint(badExtent),
                             "an oversized readback texture had a valid footprint");
                for (const auto alignment : {0u, 3u})
                {
                    RequireError(Take<RhiError>(device.GetCopyFootprint(kTarget, alignment)),
                                 {"query copy footprint",
                                  "row alignment must be a nonzero power of two",
                                  {},
                                  RhiErrorKind::InvalidUsage});
                }
                RequireUsage(device.CreateReadbackBuffer(std::numeric_limits<uint64_t>::max()),
                             "an oversized readback buffer was accepted");
                core::Require(!gpu.CountCalls(Operation::CreateBuffer) &&
                                  !gpu.CountCalls(Operation::CreateTexture),
                              "invalid descriptions reached the backend");

                BufferDesc uploadDesc{kBufferSize, MemoryUsage::Upload, BufferUsage::CopySource,
                                      "Resource description upload buffer"};
                const auto originalName = uploadDesc.debugName;
                auto upload = Take(device.CreateBuffer(uploadDesc));
                uploadDesc.debugName.clear();
                auto described = Take(device.GetBufferDesc(upload.GetHandle()));
                core::Require(described.sizeBytes == kBufferSize &&
                                  described.memoryUsage == MemoryUsage::Upload &&
                                  described.usage == BufferUsage::CopySource &&
                                  described.debugName == originalName,
                              "the upload description did not retain its creation fields");
                described.debugName.clear();
                core::Require(Take(device.GetBufferDesc(upload.GetHandle())).debugName ==
                                  originalName,
                              "the returned description could modify the registry");
                auto readback = Take(device.CreateReadbackBuffer(kBufferSize));
                const auto readbackDesc = Take(device.GetBufferDesc(readback.GetHandle()));
                core::Require(readbackDesc.sizeBytes == kBufferSize &&
                                  readbackDesc.memoryUsage == MemoryUsage::Readback &&
                                  readbackDesc.usage == BufferUsage::CopyDestination,
                              "the readback convenience API did not declare its memory and usage");

                auto colorDesc = kTarget;
                colorDesc.usage = TextureUsage::ColorAttachment;
                colorDesc.debugName = "Resource description color attachment";
                auto color = Take(device.CreateTexture(colorDesc));
                const auto savedColor = Take(device.GetTextureDesc(color.GetHandle()));
                core::Require(savedColor.usage == colorDesc.usage &&
                                  savedColor.debugName == colorDesc.debugName,
                              "the texture description did not retain its usage and name");
                auto copyDesc = kTarget;
                copyDesc.usage = TextureUsage::CopySource;
                auto source = Take(device.CreateTexture(copyDesc));
                auto gpuDestination =
                    Take(device.CreateBuffer({kBufferSize, MemoryUsage::GpuOnly, kCopyBoth}));

                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                RequireUsage(
                    list.Barrier(color.GetHandle(),
                                 {ImageLayout::Undefined, ImageLayout::CopySource, {}, kCopyRead}),
                    "a color-only texture allowed a copy source transition");
                RequireUsage(list.Barrier(source.GetHandle(), kToColor),
                             "a copy-only texture allowed a color attachment transition");
                RequireUsage(list.BeginRendering(source.GetHandle(), {1.0f, 0.0f, 0.0f, 1.0f}),
                             "a copy-only texture was accepted as a render target");
                const auto footprint = Take(device.GetCopyFootprint(copyDesc));
                const BufferImageLayout layout{0, footprint.rowPitchBytes};
                RequireUsage(
                    list.CopyTextureToBuffer(color.GetHandle(), readback.GetHandle(), layout),
                    "a color-only texture was accepted as a copy source");
                RequireUsage(list.CopyTextureToBuffer(source.GetHandle(),
                                                      gpuDestination.GetHandle(), layout),
                             "a GPU-only buffer was accepted as a readback destination");
                RequireUsage(list.Barrier(upload.GetHandle(), kCopyWrite, kHostRead),
                             "an upload buffer allowed a readback barrier");
                core::Require(!gpu.CountCalls(Operation::RecordResource),
                              "unsupported resource uses reached recording");
                Take(queue.Cancel(std::move(list)));
                const auto stale = upload.GetHandle();
                upload.Reset();
                RequireUsage(device.GetBufferDesc(stale),
                             "a retired buffer description was returned");
            }
            RequireClean(gpu);
        }

        void CheckMapDiagnosticFailure()
        {
            for (auto kind :
                 {RhiErrorKind::Backend, RhiErrorKind::ExecutionUnknown, RhiErrorKind::DeviceLost})
            {
                fake::Gpu gpu;
                {
                    auto instance = fake::CreateInstance(gpu);
                    auto device = CreateDevice(instance);
                    auto& queue = device.GetGraphicsQueue();
                    {
                        auto texture = Take(device.CreateTexture(kTarget));
                        const auto footprint = Take(device.GetCopyFootprint(kTarget));
                        auto buffer = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
                        const auto handle = buffer.GetHandle();
                        auto list = Take(queue.Begin());
                        const auto copy = Take(list.CopyTextureToBuffer(
                            texture.GetHandle(), handle, {0, footprint.rowPitchBytes}));
                        Check(list.Barrier(handle, kCopyWrite, kHostRead));
                        const auto point = Take(queue.Submit(std::move(list)));
                        gpu.Complete(point.GetValue());
                        gpu.readbackErrors[gpu.readbackIds.back()] = {
                            kind, []
                            {
#if ORIGO_PLATFORM(WINDOWS)
                                test::AllocationCounter::FailUntilCleared();
#endif
                                throw std::bad_alloc{};
                            }};
                        std::optional<RhiErrorKind> reported;
                        try
                        {
                            auto result = device.MapReadback(handle, copy);
                            reported = std::get<RhiError>(result).kind;
                        }
                        catch (const std::bad_alloc&)
                        {
                            // The fallback diagnostic itself can need an iterator proxy.
                        }
                        const auto fault = device.GetFaultKind();
#if ORIGO_PLATFORM(WINDOWS)
                        const bool injected = test::AllocationCounter::ClearPendingFailure();
                        core::Require(injected, "Map diagnostic injection did not run");
#endif
                        core::Require((!reported || *reported == kind) &&
                                          !gpu.CountCalls(Operation::Unmap),
                                      "Failed map exposed a mapping or lost its failure kind");
                        if (kind == RhiErrorKind::Backend)
                        {
                            core::Require(
                                !fault &&
                                    Take(device.MapReadback(handle, copy)).GetBytes().size() ==
                                        footprint.sizeBytes,
                                "Recoverable map fault blocked retry");
                        }
                        else
                        {
                            core::Require(
                                fault == kind && Take<RhiError>(queue.Begin()).kind == kind &&
                                    gpu.retainDevice == (kind == RhiErrorKind::ExecutionUnknown),
                                "Map failure bypassed device quarantine");
                        }
                    }
                    const auto error = std::move(device).Shutdown();
                    core::Require(kind == RhiErrorKind::Backend ? !error
                                                                : error && error->kind == kind,
                                  "Map failure lost at shutdown");
                }
                RequireNoViolations(gpu);
                core::Require(gpu.live.buffers ==
                                  (kind == RhiErrorKind::ExecutionUnknown ? 1u : 0u),
                              "Map failure left the wrong native storage lifetime");
            }
        }

        void CheckMapping()
        {
            fake::Gpu gpu;
            const RhiError mapFailed{"map readback", "native map failed"};
            gpu.Plan(Operation::Map, 1, mapFailed);
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                auto desc = kTarget;
                desc.debugName = "Resource description captured before retirement";
                auto texture = Take(device.CreateTexture(desc));
                const auto footprint = Take(device.GetCopyFootprint(desc));
                auto buffer = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
                const auto handle = buffer.GetHandle();
                constexpr uint64_t kOffset = 0;
                auto list = Take(queue.Begin());
                const auto copy = Take(list.CopyTextureToBuffer(
                    texture.GetHandle(), handle, {kOffset, footprint.rowPitchBytes}));
                Check(list.Barrier(handle, kCopyWrite, kHostRead));
                const auto point = Take(queue.Submit(std::move(list)));
                RequireUsage(device.MapReadback(handle, copy), "in-flight readback was mapped");
                gpu.Complete(point.GetValue());
                RequireError(Take<RhiError>(device.MapReadback(handle, copy)), mapFailed);
                texture.Reset();
                {
                    auto mapping = Take(device.MapReadback(handle, copy));
                    RequireUsage(device.MapReadback(handle, copy), "a second mapping was issued");
                    auto pending = Take(queue.Begin());
                    RequireUsage(pending.Barrier(handle, kCopyWrite, kHostRead),
                                 "GPU use of a mapped buffer was recorded");
                    Take(queue.Cancel(std::move(pending)));
                    auto moved = std::move(mapping);
                    buffer.Reset();
                    RequireUsage(device.MapReadback(handle, copy), "a retired buffer was mapped");
                    RequireUsage(std::move(device).Shutdown(), "shutdown accepted a live mapping");
                    const auto mappedDesc = moved.GetTextureDesc();
                    core::Require(
                        gpu.live.buffers == 1 && moved.GetBytes().size() == footprint.sizeBytes &&
                            mappedDesc.height == desc.height && mappedDesc.usage == desc.usage &&
                            mappedDesc.debugName == desc.debugName,
                        "the live mapping did not protect its buffer and metadata");
                }
                core::Require(!gpu.live.buffers && gpu.CountCalls(Operation::Unmap) == 1 &&
                                  gpu.calls[gpu.calls.size() - 2].operation == Operation::Unmap &&
                                  gpu.calls.back().operation == Operation::DestroyResource,
                              "releasing a mapping did not unmap before retirement");
                auto replacement = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
                RequireUsage(device.MapReadback(replacement.GetHandle(), copy),
                             "a record from a previous generation was accepted");
                replacement.Reset();
                Check(std::move(device).Shutdown());
            }
            RequireClean(gpu);
        }
        void CheckLinearReadback()
        {
            fake::Gpu gpu;
            fake::Gpu foreignGpu;
            const RhiError writeFailed{"write buffer", "native write failed"};
            const RhiError notEnqueued{"submit", "not enqueued"};
            gpu.Plan(Operation::WriteBuffer, 1, writeFailed);
            gpu.Plan(Operation::Submit, 1, detail::NativeNotEnqueued{notEnqueued});
            {
                const BufferDesc uploadDesc{64, MemoryUsage::Upload, BufferUsage::CopySource};
                constexpr BufferCopyRegion region{3, 5, 11};
                constexpr std::array data{std::byte{0x12}, std::byte{0x34}};
                constexpr AccessScope kCopyNone{PipelineStage::Copy, Access::None};
                auto instance = fake::CreateInstance(gpu);
                auto foreignInstance = fake::CreateInstance(foreignGpu);
                auto device = CreateDevice(instance);
                auto foreignDevice = CreateDevice(foreignInstance);
                auto upload = Take(device.CreateBuffer(uploadDesc));
                auto foreign = Take(foreignDevice.CreateBuffer(uploadDesc));
                auto target = Take(
                    device.CreateBuffer({64, MemoryUsage::GpuOnly,
                                         BufferUsage::CopySource | BufferUsage::CopyDestination}));
                auto readback = Take(device.CreateReadbackBuffer(64));
                auto other = Take(device.CreateReadbackBuffer(64));
                const auto source = upload.GetHandle();
                const auto local = target.GetHandle();
                const auto result = readback.GetHandle();
                const RhiError invalidWrite{
                    "write buffer", "invalid write range", {}, RhiErrorKind::InvalidUsage};
                RequireError(device.WriteBuffer(source, 0, {}).value(), invalidWrite);
                RequireError(device.WriteBuffer(source, 63, data).value(), invalidWrite);
                RequireError(device.WriteBuffer(source, UINT64_MAX, data).value(), invalidWrite);
                RequireUsage(device.WriteBuffer(local, 0, data), "GPU buffer accepted CPU writes");
                RequireUsage(device.WriteBuffer(result, 0, data), "readback accepted CPU writes");
                RequireUsage(device.WriteBuffer(foreign.GetHandle(), 0, data),
                             "foreign upload accepted CPU writes");
                core::Require(!gpu.CountCalls(Operation::WriteBuffer),
                              "invalid writes reached the backend");
                const auto failure = device.WriteBuffer(source, 3, data);
                core::Require(failure.has_value(), "native write error was lost");
                RequireError(*failure, writeFailed);
                Check(device.WriteBuffer(source, 3, data));

                auto& queue = device.GetGraphicsQueue();
                auto list = Take(queue.Begin());
                const RhiError invalidCopy{
                    "copy buffer", "invalid copy range", {}, RhiErrorKind::InvalidUsage};
                RequireError(list.CopyBuffer(source, local, {0, 0, 0}).value(), invalidCopy);
                RequireError(list.CopyBuffer(source, local, {63, 0, 2}).value(), invalidCopy);
                RequireError(list.CopyBuffer(source, local, {0, 63, UINT64_MAX}).value(),
                             invalidCopy);
                RequireUsage(list.CopyBuffer(local, local, region), "self copy was recorded");
                RequireUsage(list.CopyBuffer(foreign.GetHandle(), local, region),
                             "foreign buffer was copied");
                RequireUsage(list.CopyBuffer(result, local, region), "readback was a copy source");
                RequireUsage(list.CopyBuffer(source, result, region), "readback bypassed its API");
                RequireUsage(list.CopyBufferToReadback(source, local, region),
                             "readback used GPU-only memory");
                RequireUsage(list.CopyBufferToReadback(local, result, {0, UINT64_MAX, 2}),
                             "readback offset wrapped");
                RequireUsage(list.Barrier(local, kCopyNone, kCopyWrite),
                             "Copy/None source accepted");
                RequireUsage(list.Barrier(local, kCopyRead, kCopyNone),
                             "Copy/None target accepted");
                RequireUsage(list.Barrier(local, kCopyWrite, kHostRead),
                             "GPU buffer used host access");
                core::Require(!gpu.CountCalls(Operation::RecordResource),
                              "invalid commands reached the backend");

                Check(list.CopyBuffer(source, local, region));
                Check(list.Barrier(local, kCopyWrite, kCopyRead));
                const auto first = Take(list.CopyBufferToReadback(local, result, region));
                Check(list.Barrier(result, kCopyWrite, kHostRead));
                RequireUsage(device.MapReadback(result, first), "unsubmitted copy was mapped");
                RequireUsage(device.WriteBuffer(source, 60, data),
                             "pending upload allowed an overwrite");
                auto rejected = Take<NotEnqueued>(queue.Submit(std::move(list)));
                RequireError(rejected.error, notEnqueued);
                RequireUsage(device.WriteBuffer(source, 60, data),
                             "failed submit released a pending upload reference");
                const auto point = Take(queue.Submit(std::move(rejected.list)));
                RequireCalls(gpu, Operation::Submit, {point.GetValue(), point.GetValue()},
                             "retry did not reuse the reserved point");
                RequireUsage(device.WriteBuffer(source, 60, data),
                             "in-flight upload allowed an overwrite");
                auto later = Take(queue.Begin());
                Check(later.CopyBuffer(source, local, region));
                Take(queue.Cancel(std::move(later)));
                RequireUsage(device.WriteBuffer(source, 60, data),
                             "cancel released the upload's earlier in-flight use");
                RequireUsage(device.MapReadback(result, first), "in-flight readback was mapped");
                RequireUsage(device.MapReadback(other.GetHandle(), first),
                             "foreign record was mapped");
                gpu.Complete(point.GetValue());
                Check(device.WriteBuffer(source, 60, data));

                {
                    const auto mapping = Take(device.MapReadback(result, first));
                    core::Require(!mapping.GetTextureCopy() && mapping.GetOffsetBytes() == 5 &&
                                      mapping.GetBytes().size() == 11,
                                  "linear mapping did not return the exact byte range");
                    auto blocked = Take(queue.Begin());
                    const auto commands = gpu.CountCalls(Operation::RecordResource);
                    RequireUsage(blocked.CopyBufferToReadback(local, result, region),
                                 "GPU wrote to a CPU-mapped readback");
                    core::Require(gpu.CountCalls(Operation::RecordResource) == commands,
                                  "the rejected copy reached the backend");
                    Take(queue.Cancel(std::move(blocked)));
                }
                auto barrierOnly = Take(queue.Begin());
                Check(barrierOnly.Barrier(result, kCopyWrite, kHostRead));
                Take(queue.Cancel(std::move(barrierOnly)));
                static_cast<void>(Take(device.MapReadback(result, first)));

                auto next = Take(queue.Begin());
                const auto second = Take(next.CopyBufferToReadback(source, result, region));
                const auto expired = Take<RhiError>(device.MapReadback(result, first));
                core::Require(expired.kind == RhiErrorKind::InvalidUsage &&
                                  expired.message == "record is not this buffer's current copy",
                              "record was not replaced at recording time");
                Take(queue.Cancel(std::move(next)));
                RequireUsage(device.MapReadback(result, first), "cancel restored the old copy");
                RequireUsage(device.MapReadback(result, second), "cancel left a new copy record");
                Check(device.WriteBuffer(source, 60, data));

                auto unmarked = Take(queue.Begin());
                const auto unmarkedRecord =
                    Take(unmarked.CopyBufferToReadback(source, result, region));
                const auto unmarkedPoint = Take(queue.Submit(std::move(unmarked)));
                gpu.Complete(unmarkedPoint.GetValue());
                RequireUsage(device.MapReadback(result, unmarkedRecord),
                             "readback lacked a host barrier");
            }
            RequireClean(gpu);
            RequireClean(foreignGpu);
        }

        void CheckTextureTransfer()
        {
            fake::Gpu gpu;
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                auto desc = kTarget;
                desc.usage = TextureUsage::ColorAttachment | TextureUsage::CopySource |
                             TextureUsage::CopyDestination;
                auto texture = Take(device.CreateTexture(desc));
                desc.usage = TextureUsage::CopyDestination;
                auto destinationOnly = Take(device.CreateTexture(desc));
                desc.usage = TextureUsage::CopySource;
                auto sourceOnly = Take(device.CreateTexture(desc));
                const auto footprint = Take(device.GetCopyFootprint(desc, 32));
                const BufferImageLayout layout{footprint.offsetAlignment, footprint.rowPitchBytes};
                const auto size = layout.offsetBytes + footprint.sizeBytes;
                auto upload =
                    Take(device.CreateBuffer({size, MemoryUsage::Upload, BufferUsage::CopySource}));
                auto readback = Take(device.CreateReadbackBuffer(size));
                const auto target = texture.GetHandle();
                const auto source = upload.GetHandle();
                const auto result = readback.GetHandle();

                auto list = Take(queue.Begin());
                constexpr TextureTransition toDestination{
                    ImageLayout::Undefined, ImageLayout::CopyDestination, {}, kCopyWrite};
                constexpr TextureTransition toSource{
                    ImageLayout::CopyDestination, ImageLayout::CopySource, kCopyWrite, kCopyRead};
                constexpr AccessScope kCopyOrder{PipelineStage::Copy, Access::None};
                auto unsupported = toDestination;
                unsupported.source = kCopyOrder;
                RequireUsage(list.Barrier(target, unsupported),
                             "a texture barrier accepted Copy/None as its source");
                unsupported = toDestination;
                unsupported.destination = kCopyOrder;
                RequireUsage(list.Barrier(target, unsupported),
                             "a texture barrier accepted Copy/None as its destination");
                constexpr AccessScope kColorOrder{PipelineStage::ColorAttachmentOutput,
                                                  Access::None};
                unsupported = {ImageLayout::ColorAttachment, ImageLayout::ColorAttachment,
                               kColorOrder, kToColor.destination};
                RequireUsage(list.Barrier(target, unsupported),
                             "known layout accepted an execution-only source");
                unsupported.source = kToColor.destination;
                unsupported.destination = kColorOrder;
                RequireUsage(list.Barrier(target, unsupported),
                             "known layout accepted an execution-only destination");
                RequireUsage(
                    list.Barrier(target,
                                 {ImageLayout::Undefined, ImageLayout::CopySource, {}, kCopyWrite}),
                    "accepted write in CopySource");
                RequireUsage(list.Barrier(sourceOnly.GetHandle(), toDestination),
                             "accepted CopyDestination without the usage");
                RequireUsage(list.CopyBufferToTexture(source, sourceOnly.GetHandle(), layout),
                             "uploaded into a source-only texture");
                RequireUsage(list.CopyBufferToTexture(result, target, layout),
                             "uploaded from readback memory");
                RequireUsage(list.CopyTextureToBuffer(destinationOnly.GetHandle(), result, layout),
                             "read back a destination-only texture");
                core::Require(!gpu.CountCalls(Operation::RecordResource),
                              "invalid uses reached the backend");

                Check(list.Barrier(target, toDestination));
                const auto beforeUpload = gpu.CountCalls(Operation::RecordResource);
                RequireUsage(list.CopyTextureToBuffer(target, result, layout),
                             "readback accepted this batch's CopyDestination layout");
                RequireUsage(list.Barrier(target, {ImageLayout::CopySource, ImageLayout::CopySource,
                                                   kCopyRead, kCopyRead}),
                             "same-layout barrier accepted the wrong declared layout");
                const BufferImageLayout invalid[] = {
                    {layout.offsetBytes + 1, layout.rowPitchBytes},
                    {layout.offsetBytes, 4},
                    {layout.offsetBytes, layout.rowPitchBytes + 1},
                    {layout.offsetBytes + footprint.offsetAlignment, layout.rowPitchBytes},
                    {UINT64_MAX - (footprint.offsetAlignment - 1), layout.rowPitchBytes},
                };
                for (const auto& bad : invalid)
                {
                    RequireUsage(list.CopyBufferToTexture(source, target, bad),
                                 "upload accepted an invalid footprint");
                }
                core::Require(gpu.CountCalls(Operation::RecordResource) == beforeUpload,
                              "invalid upload or barrier reached native recording");
                Check(list.CopyBufferToTexture(source, target, layout));
                constexpr std::array bytes{std::byte{7}};
                RequireUsage(device.WriteBuffer(source, 0, bytes),
                             "pending texture upload allowed a staging overwrite");
                Check(list.Barrier(target, toSource));
                const auto beforeReadback = gpu.CountCalls(Operation::RecordResource);
                RequireUsage(list.CopyBufferToTexture(source, target, layout),
                             "upload accepted this batch's CopySource layout");
                for (const auto& bad : invalid)
                {
                    RequireUsage(list.CopyTextureToBuffer(target, result, bad),
                                 "readback accepted an invalid footprint");
                }
                core::Require(gpu.CountCalls(Operation::RecordResource) == beforeReadback,
                              "invalid readback reached native recording");
                const auto first = Take(list.CopyTextureToBuffer(target, result, layout));
                Check(list.Barrier(result, kCopyWrite, kHostRead));
                const auto point = Take(queue.Submit(std::move(list)));
                RequireUsage(device.WriteBuffer(source, 0, bytes),
                             "in-flight texture upload allowed a staging overwrite");
                gpu.Complete(point.GetValue());
                Check(device.WriteBuffer(source, 0, bytes));
                static_cast<void>(Take(device.MapReadback(result, first)));

                auto cancelled = Take(queue.Begin());
                const auto second = Take(cancelled.CopyTextureToBuffer(target, result, layout));
                Check(cancelled.Barrier(target,
                                        {ImageLayout::CopySource, ImageLayout::CopyDestination,
                                         kCopyRead, kCopyWrite}));
                const auto expired = Take<RhiError>(device.MapReadback(result, first));
                core::Require(expired.kind == RhiErrorKind::InvalidUsage &&
                                  expired.message == "record is not this buffer's current copy",
                              "the old readback was not replaced at recording time");
                core::Require(!Take(queue.Cancel(std::move(cancelled))),
                              "cancel published a point");
                RequireUsage(device.MapReadback(result, first), "cancel restored the old record");
                RequireUsage(device.MapReadback(result, second), "cancel kept the new record");
                auto inherited = Take(queue.Begin());
                Check(inherited.Barrier(target, {ImageLayout::CopySource, ImageLayout::CopySource,
                                                 kCopyRead, kCopyRead}));
                core::Require(!Take(queue.Cancel(std::move(inherited))),
                              "a cancelled layout leaked into the next batch");
            }
            RequireClean(gpu);
        }

        void CheckLinearReadbackFault()
        {
            fake::Gpu gpu;
            const RhiError fault{
                "fake submit", "execution is unknown", {}, RhiErrorKind::ExecutionUnknown};
            gpu.Plan(Operation::Submit, 1, fault);
            {
                auto instance = fake::CreateInstance(gpu);
                auto device = CreateDevice(instance);
                auto& queue = device.GetGraphicsQueue();
                auto upload =
                    Take(device.CreateBuffer({64, MemoryUsage::Upload, BufferUsage::CopySource}));
                auto target = Take(
                    device.CreateBuffer({64, MemoryUsage::GpuOnly,
                                         BufferUsage::CopySource | BufferUsage::CopyDestination}));
                auto readback = Take(device.CreateReadbackBuffer(64));
                const auto uploadHandle = upload.GetHandle();
                auto list = Take(queue.Begin());
                Check(list.CopyBuffer(uploadHandle, target.GetHandle(), {1, 3, 9}));
                Check(list.Barrier(target.GetHandle(), kCopyWrite, kCopyRead));
                const auto record = Take(
                    list.CopyBufferToReadback(target.GetHandle(), readback.GetHandle(), {3, 5, 9}));
                Check(list.Barrier(readback.GetHandle(), kCopyWrite, kHostRead));
                upload.Reset();
                target.Reset();
                RequireError(Take<RhiError>(queue.Submit(std::move(list))), fault);
                RequireError(Take<RhiError>(device.MapReadback(readback.GetHandle(), record)),
                             fault);
                constexpr std::array bytes{std::byte{1}};
                RequireError(device.WriteBuffer(uploadHandle, 0, bytes).value(), fault);
                readback.Reset();
                core::Require(gpu.submitted == 1 && !gpu.completed && gpu.retainDevice &&
                                  gpu.live.buffers == 3,
                              "faulted copies did not protect possibly in-flight buffers");
                RequireShutdownError(device, fault, 0, 0);
            }
            RequireNoViolations(gpu);
            core::Require(
                gpu.live.devices == 1 && gpu.live.storages == 1 && gpu.live.buffers == 3,
                "execution-unknown teardown did not retain native storage and allocations");
        }
    }

    bool RunResourceContract(std::string_view name)
    {
        if (name == "resource-identity")
        {
            CheckIdentity();
        }
        else if (name == "resource-retirement")
        {
            CheckRetirement();
        }
        else if (name == "resource-registry-growth")
        {
            CheckRegistryGrowth(BatchSettlement::Submit);
            CheckRegistryGrowth(BatchSettlement::Cancel);
        }
        else if (name == "resource-readback")
        {
            CheckMapping();
            CheckMapDiagnosticFailure();
        }
        else if (name == "resource-descriptions")
        {
            CheckDescriptions();
        }
        else if (name == "linear-readback")
        {
            CheckLinearReadback();
        }
        else if (name == "linear-readback-fault")
        {
            CheckLinearReadbackFault();
        }
        else if (name == "texture-transfer")
        {
            CheckTextureTransfer();
        }
        else
        {
            return false;
        }
        return true;
    }
}
