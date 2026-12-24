#include "ReadbackDiagnostics.h"
#include "TestExitCode.h"

#include <origo/core/Require.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/RhiError.h>
#include <origo/rhi/test/ExecutionReceipt.h>
#include <origo/rhi/test/ResultTestSupport.h>

#include <algorithm>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <utility>
#include <vector>

namespace
{
    namespace rhi = origo::rhi;
    using rhi::Access;
    using rhi::AccessScope;
    using rhi::CompletionStatus;
    using rhi::ImageLayout;
    using rhi::PipelineStage;

    const rhi::TextureDesc kTarget{2, 2};
    const rhi::TextureDesc kBusyTarget{2048, 2048};
    const rhi::TextureDesc kTransferTarget{65, 3, rhi::TextureFormat::Rgba8Unorm,
                                           rhi::TextureUsage::CopySource |
                                               rhi::TextureUsage::CopyDestination};
    const size_t kTransferRowBytes = static_cast<size_t>(kTransferTarget.width) * 4;
    constexpr uint32_t kRowAlignment = 256;
    constexpr uint64_t kWaitNs = 5'000'000'000;
    constexpr int kCancelAttempts = 16;
    constexpr AccessScope kNoAccess{PipelineStage::None, Access::None};
    constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                      Access::ColorAttachmentWrite};
    constexpr AccessScope kCopyRead{PipelineStage::Copy, Access::CopyRead};
    constexpr AccessScope kCopyWrite{PipelineStage::Copy, Access::CopyWrite};
    constexpr AccessScope kHostRead{PipelineStage::Host, Access::HostRead};

    // Keep std::get's exception when submission or cancellation returns NotEnqueued.
    template <typename T> T TakeQueueResult(std::variant<T, rhi::NotEnqueued, rhi::RhiError> result)
    {
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            rhi::tests::CheckError(*error);
        }
        return std::get<T>(std::move(result));
    }

    template <typename... Results>
    void RequireUsageError(const std::variant<Results...>& result, const char* message)
    {
        const auto* error = std::get_if<rhi::RhiError>(&result);
        origo::core::Require(error && error->kind == rhi::RhiErrorKind::InvalidUsage, message);
    }

    void Wait(rhi::Queue& queue, rhi::SyncPoint point)
    {
        origo::core::Require(rhi::tests::Take(queue.Wait(point, kWaitNs)) ==
                                 CompletionStatus::Completed,
                             "Wait timed out");
        origo::core::Require(rhi::tests::Take(queue.Query(point)) == CompletionStatus::Completed,
                             "Point was not completed");
    }

    rhi::ReadbackRecord Copy(rhi::CommandList& list, rhi::TextureHandle target,
                             rhi::BufferHandle buffer, rhi::BufferImageLayout layout)
    {
        auto record = rhi::tests::Take(list.CopyTextureToBuffer(target, buffer, layout));
        rhi::tests::Check(list.Barrier(buffer, kCopyWrite, kHostRead));
        return record;
    }

    void CaptureClears(rhi::Device& device, const rhi::tests::ReadbackOptions& options,
                       uint64_t run)
    {
        const rhi::TextureDesc desc{7, 5, rhi::TextureFormat::Rgba8Unorm};
        const auto footprint =
            rhi::tests::Take(device.GetCopyFootprint(desc, options.rowAlignment));
        const rhi::BufferImageLayout layout{
            options.backend == rhi::BackendKind::D3D12 ? footprint.offsetAlignment : 0,
            footprint.rowPitchBytes};
        auto target = rhi::tests::Take(device.CreateTexture(desc));
        auto buffer =
            rhi::tests::Take(device.CreateReadbackBuffer(layout.offsetBytes + footprint.sizeBytes));
        auto& queue = device.GetGraphicsQueue();
        for (size_t i = 0; i < options.colors.size(); ++i)
        {
            auto list = rhi::tests::Take(queue.Begin());
            rhi::tests::Check(list.Barrier(
                target.GetHandle(),
                {i == 0 ? ImageLayout::Undefined : ImageLayout::CopySource,
                 ImageLayout::ColorAttachment, i == 0 ? kNoAccess : kCopyRead, kColorWrite}));
            rhi::tests::Check(list.BeginRendering(target.GetHandle(), options.colors[i]));
            rhi::tests::Check(list.EndRendering());
            rhi::tests::Check(list.Barrier(
                target.GetHandle(),
                {ImageLayout::ColorAttachment, ImageLayout::CopySource, kColorWrite, kCopyRead}));
            const auto record = Copy(list, target.GetHandle(), buffer.GetHandle(), layout);
            auto submitted = queue.Submit(std::move(list));
            if (auto* rejected = std::get_if<rhi::NotEnqueued>(&submitted))
            {
                rhi::tests::CheckError(rejected->error);
            }
            const auto point = rhi::tests::Take(std::move(submitted));
            std::cout << "ORIGO_REPLAY submitted " << run << ' ' << i << ' ' << point.GetValue()
                      << std::endl;
            Wait(queue, point);
            const auto mapping = rhi::tests::Take(device.MapReadback(buffer.GetHandle(), record));
            origo::core::Require(mapping.GetLayout().offsetBytes == layout.offsetBytes &&
                                     mapping.GetLayout().rowPitchBytes == layout.rowPitchBytes,
                                 "Mapped layout differs from recorded clear copy");
            rhi::tests::ReportFrame(i, point, mapping);
        }
    }

    void CheckPixels(const rhi::ReadbackBufferMapping& mapped, rhi::BufferImageLayout expected)
    {
        constexpr std::array red{std::byte{255}, std::byte{0}, std::byte{0}, std::byte{255}};
        const auto layout = mapped.GetLayout();
        origo::core::Require(layout.offsetBytes == expected.offsetBytes &&
                                 layout.rowPitchBytes == expected.rowPitchBytes,
                             "Mapped layout differs from recorded copy");
        const auto bytes = mapped.GetBytes();
        const auto desc = mapped.GetTextureDesc();
        const auto textureCopy = mapped.GetTextureCopy();
        origo::core::Require(mapped.GetOffsetBytes() == expected.offsetBytes && textureCopy &&
                                 textureCopy->layout.offsetBytes == layout.offsetBytes &&
                                 textureCopy->layout.rowPitchBytes == layout.rowPitchBytes &&
                                 textureCopy->texture.width == desc.width &&
                                 textureCopy->texture.height == desc.height,
                             "Texture metadata differs from the compatibility accessors");
        for (size_t row = 0; row < desc.height; ++row)
        {
            for (size_t col = 0; col < desc.width; ++col)
            {
                const size_t offset = row * layout.rowPitchBytes + col * red.size();
                origo::core::Require(std::ranges::equal(bytes.subspan(offset, red.size()), red),
                                     "Padded readback did not contain the clear color");
            }
        }
    }

    void CheckReadback(rhi::Device& device, rhi::TextureHandle target,
                       const rhi::CopyFootprint& footprint)
    {
        const auto layout =
            rhi::BufferImageLayout{footprint.offsetAlignment, footprint.rowPitchBytes};
        auto buffer =
            rhi::tests::Take(device.CreateReadbackBuffer(layout.offsetBytes + footprint.sizeBytes));
        auto other =
            rhi::tests::Take(device.CreateReadbackBuffer(layout.offsetBytes + footprint.sizeBytes));
        auto& queue = device.GetGraphicsQueue();
        auto list = rhi::tests::Take(queue.Begin());
        RequireUsageError(queue.Begin(), "Queue accepted a second pending list");
        rhi::tests::Check(
            list.Barrier(target, {ImageLayout::Undefined, ImageLayout::ColorAttachment, kNoAccess,
                                  kColorWrite}));
        rhi::tests::Check(list.BeginRendering(target, {1.0f, 0.0f, 0.0f, 1.0f}));
        rhi::tests::Check(list.EndRendering());
        rhi::tests::Check(list.Barrier(target, {ImageLayout::ColorAttachment,
                                                ImageLayout::CopySource, kColorWrite, kCopyRead}));
        const auto red = Copy(list, target, buffer.GetHandle(), layout);
        RequireUsageError(device.MapReadback(buffer.GetHandle(), red),
                          "Unsubmitted copy could be mapped");
        auto point = TakeQueueResult(queue.Submit(std::move(list)));
        origo::core::Require(point.GetValue() == 1, "First submitted point was not 1");
        Wait(queue, point);
        RequireUsageError(device.MapReadback(other.GetHandle(), red),
                          "Record from another buffer was accepted");

        {
            const auto mapped = rhi::tests::Take(device.MapReadback(buffer.GetHandle(), red));
            CheckPixels(mapped, layout);
            auto next = rhi::tests::Take(queue.Begin());
            RequireUsageError(next.CopyTextureToBuffer(target, buffer.GetHandle(), layout),
                              "Copy into a mapped buffer was accepted");
            origo::core::Require(!TakeQueueResult(queue.Cancel(std::move(next))),
                                 "Unused reservation was submitted");
        }

        {
            // A barrier can reference an existing copy without replacing its record.
            auto pending = rhi::tests::Take(queue.Begin());
            CheckPixels(rhi::tests::Take(device.MapReadback(buffer.GetHandle(), red)), layout);
            rhi::tests::Check(pending.Barrier(buffer.GetHandle(), kCopyWrite, kHostRead));
            const auto denied = device.MapReadback(buffer.GetHandle(), red);
            RequireUsageError(denied, "A buffer used by a pending list could be mapped");
            origo::core::Require(std::get<rhi::RhiError>(denied).message ==
                                     "buffer is referenced by a pending list",
                                 "The pending buffer use was not reported");
            origo::core::Require(!TakeQueueResult(queue.Cancel(std::move(pending))),
                                 "Barrier-only list was submitted");
            CheckPixels(rhi::tests::Take(device.MapReadback(buffer.GetHandle(), red)), layout);
        }

        auto next = rhi::tests::Take(queue.Begin());
        const auto newer = Copy(next, target, buffer.GetHandle(), layout);
        RequireUsageError(device.MapReadback(buffer.GetHandle(), red),
                          "Old record was accepted after a newer copy was recorded");
        origo::core::Require(!TakeQueueResult(queue.Cancel(std::move(next))),
                             "Cancel submitted a signal");
        RequireUsageError(device.MapReadback(buffer.GetHandle(), newer),
                          "Cancelled copy could be mapped");
        RequireUsageError(device.MapReadback(buffer.GetHandle(), red),
                          "Cancellation restored a stale copy");
    }

    void CheckRetirement(rhi::Device& device, rhi::OwnedTexture& target,
                         const rhi::CopyFootprint& footprint)
    {
        const rhi::BufferImageLayout layout{0, footprint.rowPitchBytes};
        auto& queue = device.GetGraphicsQueue();
        std::cout << "Retirement submit: begin" << std::endl;
        auto list = rhi::tests::Take(queue.Begin());
        auto readback = rhi::tests::Take(device.CreateReadbackBuffer(footprint.sizeBytes));
        const auto textureHandle = target.GetHandle();
        const auto bufferHandle = readback.GetHandle();
        const auto copied = Copy(list, textureHandle, bufferHandle, layout);
        target.Reset();
        RequireUsageError(list.CopyTextureToBuffer(textureHandle, bufferHandle, layout),
                          "The logically destroyed texture accepted a new copy");
        std::cout << "Retirement submit: owner dropped" << std::endl;
        const auto submitted = TakeQueueResult(queue.Submit(std::move(list)));
        origo::core::Require(submitted.GetValue() == 2, "Unused reservations were not released");
        Wait(queue, submitted);
        std::cout << "Retirement submit: completion observed" << std::endl;
        {
            auto mapping = rhi::tests::Take(device.MapReadback(bufferHandle, copied));
            auto moved = std::move(mapping);
            readback.Reset();
            RequireUsageError(device.MapReadback(bufferHandle, copied),
                              "The logically destroyed buffer could be mapped again");
            CheckPixels(moved, layout);
        }

        // A cancelled list never runs, so it releases its references at once. A buffer that an
        // earlier submission still uses stays alive until that submission completes. The large
        // clear and copy outlast the calls before the cancel; repeat until that is observed.
        auto busy = rhi::tests::Take(device.CreateTexture(kBusyTarget));
        const auto busyFootprint = rhi::tests::Take(device.GetCopyFootprint(kBusyTarget));
        const rhi::BufferImageLayout busyLayout{0, busyFootprint.rowPitchBytes};
        bool inFlightAtCancel = false;
        for (int attempt = 1; attempt <= kCancelAttempts && !inFlightAtCancel; ++attempt)
        {
            std::cout << "Retirement cancel: begin attempt " << attempt << std::endl;
            std::optional<rhi::OwnedBuffer> buffer{
                rhi::tests::Take(device.CreateReadbackBuffer(busyFootprint.sizeBytes))};
            auto earlier = rhi::tests::Take(queue.Begin());
            const auto before = attempt == 1 ? ImageLayout::Undefined : ImageLayout::CopySource;
            const auto source = attempt == 1 ? kNoAccess : kCopyRead;
            rhi::tests::Check(earlier.Barrier(
                busy.GetHandle(), {before, ImageLayout::ColorAttachment, source, kColorWrite}));
            rhi::tests::Check(earlier.BeginRendering(busy.GetHandle(), {0.0f, 0.0f, 1.0f, 1.0f}));
            rhi::tests::Check(earlier.EndRendering());
            rhi::tests::Check(earlier.Barrier(
                busy.GetHandle(),
                {ImageLayout::ColorAttachment, ImageLayout::CopySource, kColorWrite, kCopyRead}));
            static_cast<void>(Copy(earlier, busy.GetHandle(), buffer->GetHandle(), busyLayout));
            const auto earlierPoint = TakeQueueResult(queue.Submit(std::move(earlier)));
            auto cancelled = rhi::tests::Take(queue.Begin());
            static_cast<void>(Copy(cancelled, busy.GetHandle(), buffer->GetHandle(), busyLayout));
            // Nothing polls the queue between this query and the cancel.
            inFlightAtCancel =
                rhi::tests::Take(queue.Query(earlierPoint)) == CompletionStatus::Pending;
            buffer.reset();
            origo::core::Require(!TakeQueueResult(queue.Cancel(std::move(cancelled))),
                                 "Cancel submitted a signal");
            std::cout << "Retirement cancel: owner dropped, earlier use "
                      << (inFlightAtCancel ? "pending" : "completed") << std::endl;
            Wait(queue, earlierPoint);
            std::cout << "Retirement cancel: completion observed" << std::endl;
            auto next = rhi::tests::Take(queue.Begin());
            const auto released = TakeQueueResult(queue.Submit(std::move(next)));
            origo::core::Require(released.GetValue() == earlierPoint.GetValue() + 1,
                                 "Cancel did not release its reservation");
            Wait(queue, released);
        }
        origo::core::Require(inFlightAtCancel,
                             "The earlier submission completed before every cancel");
    }

    void CheckLinearBytes(rhi::Device& device, rhi::BufferHandle buffer,
                          const rhi::ReadbackRecord& record, uint64_t offset,
                          std::span<const std::byte> expected)
    {
        const auto mapping = rhi::tests::Take(device.MapReadback(buffer, record));
        origo::core::Require(mapping.GetOffsetBytes() == offset && !mapping.GetTextureCopy(),
                             "Linear mapping metadata differs from the recorded range");
        origo::core::Require(std::ranges::equal(mapping.GetBytes(), expected),
                             "Linear readback bytes differ");
    }

    void CheckLinearReadback(rhi::Device& device)
    {
        using rhi::BufferUsage;
        using rhi::MemoryUsage;
        constexpr uint64_t kUploadOffset = 3;
        constexpr uint64_t kGpuOffset = 5;
        constexpr uint64_t kOldOffset = 9;
        constexpr uint64_t kNewOffset = 11;
        constexpr uint64_t kPatchSource = 27;
        constexpr uint64_t kPatchOffset = 5;
        std::array<std::byte, 17> original{};
        for (size_t index = 0; index < original.size(); ++index)
        {
            original[index] = std::byte(0x70 + index);
        }
        constexpr std::array patch{std::byte{1}, std::byte{3},  std::byte{5}, std::byte{7},
                                   std::byte{9}, std::byte{11}, std::byte{13}};
        auto expected = original;
        std::ranges::copy(patch, expected.begin() + kPatchOffset);

        auto staging = rhi::tests::Take(
            device.CreateBuffer({48, MemoryUsage::Upload, BufferUsage::CopySource}));
        auto gpu = rhi::tests::Take(device.CreateBuffer(
            {32, MemoryUsage::GpuOnly, BufferUsage::CopySource | BufferUsage::CopyDestination}));
        auto oldResult = rhi::tests::Take(device.CreateReadbackBuffer(32));
        auto newResult = rhi::tests::Take(device.CreateReadbackBuffer(32));
        const auto upload = staging.GetHandle();
        const auto target = gpu.GetHandle();
        const auto oldBuffer = oldResult.GetHandle();
        const auto newBuffer = newResult.GetHandle();
        rhi::tests::Check(device.WriteBuffer(upload, kUploadOffset, original));
        rhi::tests::Check(device.WriteBuffer(upload, kPatchSource, patch));

        auto& queue = device.GetGraphicsQueue();
        auto list = rhi::tests::Take(queue.Begin());
        rhi::tests::Check(
            list.CopyBuffer(upload, target, {kUploadOffset, kGpuOffset, original.size()}));
        rhi::tests::Check(list.Barrier(target, kCopyWrite, kCopyRead));
        const auto oldRecord = rhi::tests::Take(list.CopyBufferToReadback(
            target, oldBuffer, {kGpuOffset, kOldOffset, original.size()}));
        rhi::tests::Check(list.Barrier(oldBuffer, kCopyWrite, kHostRead));
        const auto overwritten = rhi::tests::Take(list.CopyBufferToReadback(
            target, newBuffer, {kGpuOffset, kNewOffset, original.size()}));
        rhi::tests::Check(list.Barrier(target, kCopyRead, kCopyWrite));
        rhi::tests::Check(list.Barrier(upload, kCopyRead, kCopyRead));
        rhi::tests::Check(list.CopyBuffer(upload, target,
                                          {kPatchSource, kGpuOffset + kPatchOffset, patch.size()}));
        rhi::tests::Check(list.Barrier(target, kCopyWrite, kCopyRead));
        rhi::tests::Check(list.Barrier(newBuffer, kCopyWrite, kCopyWrite));
        const auto newRecord = rhi::tests::Take(list.CopyBufferToReadback(
            target, newBuffer, {kGpuOffset, kNewOffset, expected.size()}));
        rhi::tests::Check(list.Barrier(newBuffer, kCopyWrite, kHostRead));
        RequireUsageError(device.MapReadback(newBuffer, overwritten), "Replaced record was mapped");
        RequireUsageError(device.MapReadback(newBuffer, newRecord), "Unsubmitted copy was mapped");
        Wait(queue, TakeQueueResult(queue.Submit(std::move(list))));
        CheckLinearBytes(device, oldBuffer, oldRecord, kOldOffset, original);
        CheckLinearBytes(device, newBuffer, newRecord, kNewOffset, expected);
        rhi::tests::Check(device.WriteBuffer(upload, kPatchSource, patch));
    }

    std::vector<std::byte> MakeTexturePayload(const rhi::CopyFootprint& footprint, unsigned seed)
    {
        std::vector<std::byte> payload(static_cast<size_t>(footprint.sizeBytes), std::byte{0xd5});
        for (size_t row = 0; row < kTransferTarget.height; ++row)
        {
            for (size_t col = 0; col < kTransferTarget.width; ++col)
            {
                for (size_t channel = 0; channel < 4; ++channel)
                {
                    const auto index = row * footprint.rowPitchBytes + col * 4 + channel;
                    payload[index] =
                        static_cast<std::byte>((seed + row * 53 + col * 3 + channel * 29) % 256);
                }
            }
        }
        return payload;
    }

    void CheckTexturePayload(rhi::Device& device, rhi::BufferHandle buffer,
                             const rhi::ReadbackRecord& record, rhi::BufferImageLayout layout,
                             std::span<const std::byte> expected)
    {
        const auto mapping = rhi::tests::Take(device.MapReadback(buffer, record));
        const auto copy = mapping.GetTextureCopy();
        origo::core::Require(
            copy && copy->texture.width == kTransferTarget.width &&
                copy->texture.height == kTransferTarget.height &&
                copy->texture.format == kTransferTarget.format &&
                copy->layout.offsetBytes == layout.offsetBytes &&
                copy->layout.rowPitchBytes == layout.rowPitchBytes &&
                mapping.GetOffsetBytes() == layout.offsetBytes &&
                mapping.GetBytes().size() == expected.size(),
            "Texture transfer readback metadata differs from its recorded footprint");
        for (size_t row = 0; row < kTransferTarget.height; ++row)
        {
            const auto offset = row * layout.rowPitchBytes;
            origo::core::Require(
                std::ranges::equal(mapping.GetBytes().subspan(offset, kTransferRowBytes),
                                   expected.subspan(offset, kTransferRowBytes)),
                "Texture transfer returned different texels");
        }
    }

    void CheckTextureTransfer(rhi::Device& device)
    {
        using rhi::BufferUsage;
        using rhi::MemoryUsage;
        auto texture = rhi::tests::Take(device.CreateTexture(kTransferTarget));
        const auto footprint =
            rhi::tests::Take(device.GetCopyFootprint(kTransferTarget, kRowAlignment));
        const rhi::BufferImageLayout uploadLayout{footprint.offsetAlignment,
                                                  footprint.rowPitchBytes};
        const rhi::BufferImageLayout readbackLayout{uint64_t{2} * footprint.offsetAlignment,
                                                    footprint.rowPitchBytes};
        origo::core::Require(uploadLayout.offsetBytes &&
                                 footprint.rowPitchBytes > kTransferRowBytes,
                             "Expected a nonzero offset and padded rows");
        const rhi::BufferDesc uploadDesc{uploadLayout.offsetBytes + footprint.sizeBytes,
                                         MemoryUsage::Upload, BufferUsage::CopySource};
        auto original = rhi::tests::Take(device.CreateBuffer(uploadDesc));
        auto replacement = rhi::tests::Take(device.CreateBuffer(uploadDesc));
        auto firstResult = rhi::tests::Take(
            device.CreateReadbackBuffer(readbackLayout.offsetBytes + footprint.sizeBytes));
        auto finalResult = rhi::tests::Take(
            device.CreateReadbackBuffer(readbackLayout.offsetBytes + footprint.sizeBytes));
        const auto before = MakeTexturePayload(footprint, 13);
        const auto after = MakeTexturePayload(footprint, 151);
        rhi::tests::Check(
            device.WriteBuffer(original.GetHandle(), uploadLayout.offsetBytes, before));
        rhi::tests::Check(
            device.WriteBuffer(replacement.GetHandle(), uploadLayout.offsetBytes, after));
        const auto target = texture.GetHandle();
        const rhi::TextureTransition toSource{ImageLayout::CopyDestination, ImageLayout::CopySource,
                                              kCopyWrite, kCopyRead};

        auto& queue = device.GetGraphicsQueue();
        auto first = rhi::tests::Take(queue.Begin());
        rhi::tests::Check(first.Barrier(
            target, {ImageLayout::Undefined, ImageLayout::CopyDestination, kNoAccess, kCopyWrite}));
        rhi::tests::Check(first.CopyBufferToTexture(original.GetHandle(), target, uploadLayout));
        rhi::tests::Check(first.Barrier(target, toSource));
        const auto firstRecord = Copy(first, target, firstResult.GetHandle(), readbackLayout);
        Wait(queue, TakeQueueResult(queue.Submit(std::move(first))));
        CheckTexturePayload(device, firstResult.GetHandle(), firstRecord, readbackLayout, before);

        auto producer = rhi::tests::Take(queue.Begin());
        rhi::tests::Check(
            producer.Barrier(target, {ImageLayout::CopySource, ImageLayout::CopyDestination,
                                      kCopyRead, kCopyWrite}));
        rhi::tests::Check(producer.CopyBufferToTexture(original.GetHandle(), target, uploadLayout));
        rhi::tests::Check(
            producer.Barrier(target, {ImageLayout::CopyDestination, ImageLayout::CopyDestination,
                                      kCopyWrite, kCopyWrite}));
        rhi::tests::Check(
            producer.CopyBufferToTexture(replacement.GetHandle(), target, uploadLayout));
        const auto produced = TakeQueueResult(queue.Submit(std::move(producer)));

        // The consumer inherits the producer's layout and submits on the same queue.
        auto consumer = rhi::tests::Take(queue.Begin());
        rhi::tests::Check(consumer.Barrier(target, toSource));
        const auto finalRecord = Copy(consumer, target, finalResult.GetHandle(), readbackLayout);
        const auto consumed = TakeQueueResult(queue.Submit(std::move(consumer)));
        origo::core::Require(
            consumed.GetValue() == produced.GetValue() + 1,
            "Texture transfer did not use consecutive submissions on the graphics queue");
        Wait(queue, consumed);
        CheckTexturePayload(device, finalResult.GetHandle(), finalRecord, readbackLayout, after);
        std::cout << "Texture transfer: passed (65x3 RGBA8, upload offset "
                  << uploadLayout.offsetBytes << ", readback offset " << readbackLayout.offsetBytes
                  << ", row pitch " << footprint.rowPitchBytes << " bytes)\n";
    }

    void CheckShaderBarriers(rhi::Device& device)
    {
        constexpr auto stages = PipelineStage::VertexShader | PipelineStage::FragmentShader |
                                PipelineStage::ComputeShader;
        constexpr AccessScope sampled{stages, Access::ShaderRead};
        constexpr AccessScope constant{stages, Access::ConstantRead};
        auto desc = kTransferTarget;
        desc.usage = desc.usage | rhi::TextureUsage::Sampled;
        auto texture = rhi::tests::Take(device.CreateTexture(desc));
        const auto footprint = rhi::tests::Take(device.GetCopyFootprint(desc, kRowAlignment));
        const rhi::BufferImageLayout layout{0, footprint.rowPitchBytes};
        auto upload = rhi::tests::Take(device.CreateBuffer(
            {footprint.sizeBytes, rhi::MemoryUsage::Upload, rhi::BufferUsage::CopySource}));
        auto readback = rhi::tests::Take(device.CreateReadbackBuffer(footprint.sizeBytes));
        const auto payload = MakeTexturePayload(footprint, 37);
        rhi::tests::Check(device.WriteBuffer(upload.GetHandle(), 0, payload));
        auto buffer = rhi::tests::Take(device.CreateBuffer(
            {256, rhi::MemoryUsage::GpuOnly,
             rhi::BufferUsage::CopyDestination | rhi::BufferUsage::ShaderRead |
                 rhi::BufferUsage::ConstantBuffer | rhi::BufferUsage::ShaderReadWrite}));
        const auto image = texture.GetHandle();
        const auto data = buffer.GetHandle();
        auto& queue = device.GetGraphicsQueue();
        auto list = rhi::tests::Take(queue.Begin());
        rhi::tests::Check(list.Barrier(
            image, {ImageLayout::Undefined, ImageLayout::CopyDestination, kNoAccess, kCopyWrite}));
        rhi::tests::Check(list.CopyBufferToTexture(upload.GetHandle(), image, layout));
        rhi::tests::Check(list.Barrier(image, {ImageLayout::CopyDestination,
                                               ImageLayout::ShaderReadOnly, kCopyWrite, sampled}));
        rhi::tests::Check(list.Barrier(
            image, {ImageLayout::ShaderReadOnly, ImageLayout::ShaderReadOnly, sampled, sampled}));
        rhi::tests::Check(list.Barrier(image, {ImageLayout::ShaderReadOnly,
                                               ImageLayout::CopyDestination, sampled, kCopyWrite}));
        rhi::tests::Check(list.Barrier(
            image, {ImageLayout::CopyDestination, ImageLayout::CopySource, kCopyWrite, kCopyRead}));
        const auto record = Copy(list, image, readback.GetHandle(), layout);
        rhi::tests::Check(list.CopyBuffer(upload.GetHandle(), data, {0, 0, 256}));
        rhi::tests::Check(list.Barrier(data, kCopyWrite, sampled));
        constexpr AccessScope computePixel{
            PipelineStage::ComputeShader | PipelineStage::FragmentShader, Access::ShaderRead};
        constexpr AccessScope computeVertex{
            PipelineStage::ComputeShader | PipelineStage::VertexShader, Access::ConstantRead};
        rhi::tests::Check(list.Barrier(data, sampled, computeVertex));
        rhi::tests::Check(list.Barrier(data, computeVertex, computePixel));
        rhi::tests::Check(list.Barrier(data, computePixel, constant));
        const auto illegal = list.Barrier(data, {stages, Access::ShaderReadWrite}, sampled);
        origo::core::Require(illegal && illegal->kind == rhi::RhiErrorKind::InvalidUsage,
                             "mixed shader stages accepted unordered writes");
        rhi::tests::Check(list.Barrier(data, constant, kCopyWrite));
        Wait(queue, TakeQueueResult(queue.Submit(std::move(list))));
        CheckTexturePayload(device, readback.GetHandle(), record, layout, payload);
    }

    void CheckTextureDiscardOrder(rhi::Device& device)
    {
        auto desc = kTransferTarget;
        desc.usage = desc.usage | rhi::TextureUsage::ColorAttachment;
        auto texture = rhi::tests::Take(device.CreateTexture(desc));
        const auto target = texture.GetHandle();
        const auto footprint = rhi::tests::Take(device.GetCopyFootprint(desc, kRowAlignment));
        const rhi::BufferImageLayout layout{footprint.offsetAlignment, footprint.rowPitchBytes};
        const auto size = layout.offsetBytes + footprint.sizeBytes;
        auto upload = rhi::tests::Take(
            device.CreateBuffer({size, rhi::MemoryUsage::Upload, rhi::BufferUsage::CopySource}));
        auto readback = rhi::tests::Take(device.CreateReadbackBuffer(size));
        const auto payload = MakeTexturePayload(footprint, 73);
        rhi::tests::Check(device.WriteBuffer(upload.GetHandle(), layout.offsetBytes, payload));

        auto& queue = device.GetGraphicsQueue();
        auto list = rhi::tests::Take(queue.Begin());
        rhi::tests::Check(
            list.Barrier(target, {ImageLayout::Undefined, ImageLayout::ColorAttachment, kNoAccess,
                                  kColorWrite}));
        rhi::tests::Check(list.BeginRendering(target, {1.0f, 0.0f, 0.0f, 1.0f}));
        rhi::tests::Check(list.EndRendering());

        constexpr AccessScope kColorOrder{PipelineStage::ColorAttachmentOutput, Access::None};
        constexpr rhi::TextureTransition kColorDependency{
            ImageLayout::ColorAttachment, ImageLayout::ColorAttachment, kColorWrite, kColorWrite};
        // A discard can still conflict with earlier writes in Vulkan. Make the clear's writes
        // available separately from the discard barrier's execution-only source scope.
        rhi::tests::Check(list.Barrier(target, kColorDependency));
        rhi::tests::Check(
            list.Barrier(target, {ImageLayout::Undefined, ImageLayout::CopyDestination, kColorOrder,
                                  kCopyWrite}));
        rhi::tests::Check(list.CopyBufferToTexture(upload.GetHandle(), target, layout));
        rhi::tests::Check(list.Barrier(target, {ImageLayout::CopyDestination,
                                                ImageLayout::CopySource, kCopyWrite, kCopyRead}));
        const auto record = Copy(list, target, readback.GetHandle(), layout);
        Wait(queue, TakeQueueResult(queue.Submit(std::move(list))));
        CheckTexturePayload(device, readback.GetHandle(), record, layout, payload);
    }

    void CheckDevice(rhi::Device& device)
    {
        {
            auto target = rhi::tests::Take(device.CreateTexture(kTarget));
            const auto footprint =
                rhi::tests::Take(device.GetCopyFootprint(kTarget, kRowAlignment));
            CheckReadback(device, target.GetHandle(), footprint);
            CheckRetirement(device, target, footprint);
        }
        rhi::tests::Check(std::move(device).Shutdown());
    }

    void CheckResourceDescriptions(rhi::Device& device)
    {
        using rhi::BufferUsage;
        using rhi::MemoryUsage;
        constexpr uint64_t kBufferSize = 64;
        const rhi::BufferDesc buffers[] = {
            {kBufferSize, MemoryUsage::GpuOnly, BufferUsage::CopySource, "GPU copy source"},
            {kBufferSize, MemoryUsage::GpuOnly, BufferUsage::CopyDestination,
             "GPU copy destination"},
            {kBufferSize, MemoryUsage::GpuOnly,
             BufferUsage::CopySource | BufferUsage::CopyDestination,
             "GPU staging destination and readback source"},
            {kBufferSize, MemoryUsage::Upload, BufferUsage::CopySource, "Upload buffer"},
            {kBufferSize, MemoryUsage::Readback, BufferUsage::CopyDestination, "Readback buffer"},
        };
        for (const auto& desc : buffers)
        {
            auto owned = rhi::tests::Take(device.CreateBuffer(desc));
            const auto saved = rhi::tests::Take(device.GetBufferDesc(owned.GetHandle()));
            origo::core::Require(saved.sizeBytes == desc.sizeBytes &&
                                     saved.memoryUsage == desc.memoryUsage &&
                                     saved.usage == desc.usage && saved.debugName == desc.debugName,
                                 "Buffer description differs from its creation fields");
        }
        for (const auto usage :
             {rhi::TextureUsage::ColorAttachment, rhi::TextureUsage::CopySource,
              rhi::TextureUsage::CopyDestination,
              rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopyDestination})
        {
            auto desc = kTarget;
            desc.usage = usage;
            desc.debugName = "Single-usage offscreen texture";
            auto owned = rhi::tests::Take(device.CreateTexture(desc));
            const auto saved = rhi::tests::Take(device.GetTextureDesc(owned.GetHandle()));
            origo::core::Require(saved.width == desc.width && saved.height == desc.height &&
                                     saved.format == desc.format && saved.usage == usage &&
                                     saved.debugName == desc.debugName,
                                 "Texture description differs from its creation fields");
        }
    }

    void CheckDeviceIdentity(rhi::Instance& instance, rhi::AdapterId adapter, rhi::Device& device)
    {
        auto source = rhi::tests::Take(device.CreateTexture(kTarget));
        auto other = rhi::tests::Take(instance.CreateDevice(adapter, {}));
        auto target = rhi::tests::Take(other.CreateTexture(kTarget));
        RequireUsageError(other.GetTextureDesc(source.GetHandle()),
                          "A second device on the same adapter accepted a foreign handle");
        auto& queue = other.GetGraphicsQueue();
        auto list = rhi::tests::Take(queue.Begin());
        const auto invalid = list.BeginRendering(source.GetHandle(), {1.0f, 0.0f, 0.0f, 1.0f});
        origo::core::Require(invalid && invalid->kind == rhi::RhiErrorKind::InvalidUsage,
                             "A second device on the same adapter recorded with a foreign handle");
        origo::core::Require(!TakeQueueResult(queue.Cancel(std::move(list))),
                             "Unused reservation was submitted");
        origo::core::Require(rhi::tests::Take(other.GetTextureDesc(target.GetHandle())).width ==
                                 kTarget.width,
                             "The new device rejected its own handle");
        target.Reset();
        rhi::tests::Check(std::move(other).Shutdown());
    }
}

int main(int argc, char** argv)
{
    using Scenario = rhi::tests::ReadbackScenario;
    using rhi::tests::ExitCode;
    rhi::tests::ReadbackOptions options;
    try
    {
        options = rhi::tests::ParseReadbackOptions(argc, argv);
    }
    catch (const std::invalid_argument& error)
    {
        std::cerr << error.what()
                  << "\nUsage: origo-rhi-readback-tests "
                     "[--backend vulkan|d3d12 | --d3d12] [--adapter ID] "
                     "[--linear|--texture-transfer|--shader-barriers|--list-adapters|"
                     "--capture-clears R G B A R G B A [--readback-row-alignment BYTES]]\n";
        return static_cast<int>(ExitCode::InvalidArguments);
    }
    try
    {
        const auto scenario = options.scenario;
        uint64_t run = 0;
        if (scenario == Scenario::CaptureClears)
        {
            // No App dependency. Each clear invocation owns exactly one Run.
            std::random_device random;
            run = std::uniform_int_distribution<uint64_t>{1, UINT64_MAX}(random);
            rhi::tests::ReportRun(run);
        }
        auto instance = rhi::tests::Take(rhi::Instance::Create({options.backend}));
        std::optional<rhi::BindlessDesc> bindless;
        if (scenario == Scenario::ShaderBarriers)
        {
            bindless = rhi::BindlessDesc{2, 4};
        }
        auto selection = rhi::SelectAdapters(
            rhi::tests::Take(instance.EnumerateAdapters({.bindless = bindless})), options.adapter);
        if (scenario == Scenario::ListAdapters || scenario == Scenario::CaptureClears ||
            options.adapter)
        {
            rhi::tests::PrintAdapters(instance, selection);
            if (scenario == Scenario::ListAdapters)
            {
                return 0;
            }
        }
        origo::core::Require(!rhi::tests::HasAmbiguousUuid(selection),
                             "Requested adapter UUID matches more than one adapter");
        size_t tested = 0;
        for (const auto index : selection.attempts)
        {
            const auto& candidate = selection.candidates[index];
            if (scenario == Scenario::CaptureClears || options.adapter)
            {
                std::cout << "Attempt: candidate " << index << " (" << candidate.adapter.name
                          << ")\n";
            }
            auto created = instance.CreateDevice(candidate.id, {.bindless = bindless});
            if (const auto* rejected = std::get_if<rhi::AdapterRejection>(&created))
            {
                for (const auto& reason : rejected->reasons)
                {
                    std::cout << "Rejected " << candidate.adapter.name << ": " << reason << '\n';
                }
                continue;
            }
            auto device = rhi::tests::Take(std::move(created));
            const auto& actual = device.GetAdapterInfo();
            std::cout << "Adapter: " << actual.name << std::endl;
            origo::core::Require(actual.deviceUuid == candidate.adapter.deviceUuid &&
                                     actual.deviceLuid == candidate.adapter.deviceLuid,
                                 "Created device differs from the selected candidate");
            if (scenario == Scenario::CaptureClears)
            {
                rhi::tests::ReportExecutionDevice(instance, device);
                CaptureClears(device, options, run);
                rhi::tests::Check(std::move(device).Shutdown());
                return 0;
            }
            if (scenario == Scenario::Linear)
            {
                CheckLinearReadback(device);
                rhi::tests::Check(std::move(device).Shutdown());
                std::cout << "Linear staging, barriers and readback: passed\n";
            }
            else if (scenario == Scenario::TextureTransfer)
            {
                CheckTextureTransfer(device);
                CheckTextureDiscardOrder(device);
                rhi::tests::Check(std::move(device).Shutdown());
            }
            else if (scenario == Scenario::ShaderBarriers)
            {
                CheckShaderBarriers(device);
                rhi::tests::Check(std::move(device).Shutdown());
                std::cout << "Vertex and fragment shader barriers: completed\n";
            }
            else
            {
                CheckDeviceIdentity(instance, candidate.id, device);
                CheckResourceDescriptions(device);
                CheckDevice(device);
                std::cout << "Readback and retirement: passed\n";
            }
            ++tested;
        }
        if (!tested)
        {
            const auto error = rhi::DescribeSelectionFailure(selection, "readback device");
            std::cout << rhi::FormatError(error) << '\n';
            if (options.adapter)
            {
                return static_cast<int>(ExitCode::Failure);
            }
            if (scenario == Scenario::CaptureClears)
            {
                std::cout << "ORIGO_READBACK no-adapter\n";
            }
            return static_cast<int>(ExitCode::NoAdapter);
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
