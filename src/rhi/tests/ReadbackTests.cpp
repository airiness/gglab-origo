#include "TestExitCode.h"

#include <origo/core/Require.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/RhiError.h>

#include <algorithm>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>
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

    void Check(const std::optional<rhi::RhiError>& error)
    {
        if (error)
        {
            throw std::runtime_error(rhi::FormatError(*error));
        }
    }

    template <typename T, typename... Errors> T Take(std::variant<T, Errors...> result)
    {
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            Check(*error);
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
        origo::core::Require(Take(queue.Wait(point, kWaitNs)) == CompletionStatus::Completed,
                             "Wait timed out");
        origo::core::Require(Take(queue.Query(point)) == CompletionStatus::Completed,
                             "Point was not completed");
    }

    rhi::ReadbackRecord Copy(rhi::CommandList& list, rhi::TextureHandle target,
                             rhi::BufferHandle buffer, rhi::BufferImageLayout layout)
    {
        auto record = Take(list.CopyTextureToBuffer(target, buffer, layout));
        Check(list.Barrier(buffer, kCopyWrite, kHostRead));
        return record;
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
        auto buffer = Take(device.CreateReadbackBuffer(layout.offsetBytes + footprint.sizeBytes));
        auto other = Take(device.CreateReadbackBuffer(layout.offsetBytes + footprint.sizeBytes));
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        RequireUsageError(queue.Begin(), "Queue accepted a second pending list");
        Check(list.Barrier(target, {ImageLayout::Undefined, ImageLayout::ColorAttachment, kNoAccess,
                                    kColorWrite}));
        Check(list.BeginRendering(target, {1.0f, 0.0f, 0.0f, 1.0f}));
        Check(list.EndRendering());
        Check(list.Barrier(target, {ImageLayout::ColorAttachment, ImageLayout::CopySource,
                                    kColorWrite, kCopyRead}));
        const auto red = Copy(list, target, buffer.GetHandle(), layout);
        RequireUsageError(device.MapReadback(buffer.GetHandle(), red),
                          "Unsubmitted copy could be mapped");
        auto point = Take(queue.Submit(std::move(list)));
        origo::core::Require(point.GetValue() == 1, "First submitted point was not 1");
        Wait(queue, point);
        RequireUsageError(device.MapReadback(other.GetHandle(), red),
                          "Record from another buffer was accepted");

        {
            const auto mapped = Take(device.MapReadback(buffer.GetHandle(), red));
            CheckPixels(mapped, layout);
            auto next = Take(queue.Begin());
            RequireUsageError(next.CopyTextureToBuffer(target, buffer.GetHandle(), layout),
                              "Copy into a mapped buffer was accepted");
            origo::core::Require(!Take(queue.Cancel(std::move(next))),
                                 "Unused reservation was submitted");
        }

        {
            // A barrier can reference an existing copy without replacing its record.
            auto pending = Take(queue.Begin());
            CheckPixels(Take(device.MapReadback(buffer.GetHandle(), red)), layout);
            Check(pending.Barrier(buffer.GetHandle(), kCopyWrite, kHostRead));
            const auto denied = device.MapReadback(buffer.GetHandle(), red);
            RequireUsageError(denied, "A buffer used by a pending list could be mapped");
            origo::core::Require(std::get<rhi::RhiError>(denied).message ==
                                     "buffer is referenced by a pending list",
                                 "The pending buffer use was not reported");
            origo::core::Require(!Take(queue.Cancel(std::move(pending))),
                                 "Barrier-only list was submitted");
            CheckPixels(Take(device.MapReadback(buffer.GetHandle(), red)), layout);
        }

        auto next = Take(queue.Begin());
        const auto newer = Copy(next, target, buffer.GetHandle(), layout);
        RequireUsageError(device.MapReadback(buffer.GetHandle(), red),
                          "Old record was accepted after a newer copy was recorded");
        origo::core::Require(!Take(queue.Cancel(std::move(next))), "Cancel submitted a signal");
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
        auto list = Take(queue.Begin());
        auto readback = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
        const auto textureHandle = target.GetHandle();
        const auto bufferHandle = readback.GetHandle();
        const auto copied = Copy(list, textureHandle, bufferHandle, layout);
        target.Reset();
        RequireUsageError(list.CopyTextureToBuffer(textureHandle, bufferHandle, layout),
                          "The logically destroyed texture accepted a new copy");
        std::cout << "Retirement submit: owner dropped" << std::endl;
        const auto submitted = Take(queue.Submit(std::move(list)));
        origo::core::Require(submitted.GetValue() == 2, "Unused reservations were not released");
        Wait(queue, submitted);
        std::cout << "Retirement submit: completion observed" << std::endl;
        {
            auto mapping = Take(device.MapReadback(bufferHandle, copied));
            auto moved = std::move(mapping);
            readback.Reset();
            RequireUsageError(device.MapReadback(bufferHandle, copied),
                              "The logically destroyed buffer could be mapped again");
            CheckPixels(moved, layout);
        }

        // A cancelled list never runs, so it releases its references at once. A buffer that an
        // earlier submission still uses stays alive until that submission completes. The large
        // clear and copy outlast the calls before the cancel; repeat until that is observed.
        auto busy = Take(device.CreateTexture(kBusyTarget));
        const auto busyFootprint = Take(device.GetCopyFootprint(kBusyTarget));
        const rhi::BufferImageLayout busyLayout{0, busyFootprint.rowPitchBytes};
        bool inFlightAtCancel = false;
        for (int attempt = 1; attempt <= kCancelAttempts && !inFlightAtCancel; ++attempt)
        {
            std::cout << "Retirement cancel: begin attempt " << attempt << std::endl;
            std::optional<rhi::OwnedBuffer> buffer{
                Take(device.CreateReadbackBuffer(busyFootprint.sizeBytes))};
            auto earlier = Take(queue.Begin());
            const auto before = attempt == 1 ? ImageLayout::Undefined : ImageLayout::CopySource;
            const auto source = attempt == 1 ? kNoAccess : kCopyRead;
            Check(earlier.Barrier(busy.GetHandle(),
                                  {before, ImageLayout::ColorAttachment, source, kColorWrite}));
            Check(earlier.BeginRendering(busy.GetHandle(), {0.0f, 0.0f, 1.0f, 1.0f}));
            Check(earlier.EndRendering());
            Check(earlier.Barrier(
                busy.GetHandle(),
                {ImageLayout::ColorAttachment, ImageLayout::CopySource, kColorWrite, kCopyRead}));
            static_cast<void>(Copy(earlier, busy.GetHandle(), buffer->GetHandle(), busyLayout));
            const auto earlierPoint = Take(queue.Submit(std::move(earlier)));
            auto cancelled = Take(queue.Begin());
            static_cast<void>(Copy(cancelled, busy.GetHandle(), buffer->GetHandle(), busyLayout));
            // Nothing polls the queue between this query and the cancel.
            inFlightAtCancel = Take(queue.Query(earlierPoint)) == CompletionStatus::Pending;
            buffer.reset();
            origo::core::Require(!Take(queue.Cancel(std::move(cancelled))),
                                 "Cancel submitted a signal");
            std::cout << "Retirement cancel: owner dropped, earlier use "
                      << (inFlightAtCancel ? "pending" : "completed") << std::endl;
            Wait(queue, earlierPoint);
            std::cout << "Retirement cancel: completion observed" << std::endl;
            auto next = Take(queue.Begin());
            const auto released = Take(queue.Submit(std::move(next)));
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
        const auto mapping = Take(device.MapReadback(buffer, record));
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

        auto staging =
            Take(device.CreateBuffer({48, MemoryUsage::Upload, BufferUsage::CopySource}));
        auto gpu = Take(device.CreateBuffer(
            {32, MemoryUsage::GpuOnly, BufferUsage::CopySource | BufferUsage::CopyDestination}));
        auto oldResult = Take(device.CreateReadbackBuffer(32));
        auto newResult = Take(device.CreateReadbackBuffer(32));
        const auto upload = staging.GetHandle();
        const auto target = gpu.GetHandle();
        const auto oldBuffer = oldResult.GetHandle();
        const auto newBuffer = newResult.GetHandle();
        Check(device.WriteBuffer(upload, kUploadOffset, original));
        Check(device.WriteBuffer(upload, kPatchSource, patch));

        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        Check(list.CopyBuffer(upload, target, {kUploadOffset, kGpuOffset, original.size()}));
        Check(list.Barrier(target, kCopyWrite, kCopyRead));
        const auto oldRecord = Take(list.CopyBufferToReadback(
            target, oldBuffer, {kGpuOffset, kOldOffset, original.size()}));
        Check(list.Barrier(oldBuffer, kCopyWrite, kHostRead));
        const auto overwritten = Take(list.CopyBufferToReadback(
            target, newBuffer, {kGpuOffset, kNewOffset, original.size()}));
        Check(list.Barrier(target, kCopyRead, kCopyWrite));
        Check(list.Barrier(upload, kCopyRead, kCopyRead));
        Check(list.CopyBuffer(upload, target,
                              {kPatchSource, kGpuOffset + kPatchOffset, patch.size()}));
        Check(list.Barrier(target, kCopyWrite, kCopyRead));
        Check(list.Barrier(newBuffer, kCopyWrite, kCopyWrite));
        const auto newRecord = Take(list.CopyBufferToReadback(
            target, newBuffer, {kGpuOffset, kNewOffset, expected.size()}));
        Check(list.Barrier(newBuffer, kCopyWrite, kHostRead));
        RequireUsageError(device.MapReadback(newBuffer, overwritten), "Replaced record was mapped");
        RequireUsageError(device.MapReadback(newBuffer, newRecord), "Unsubmitted copy was mapped");
        Wait(queue, Take(queue.Submit(std::move(list))));
        CheckLinearBytes(device, oldBuffer, oldRecord, kOldOffset, original);
        CheckLinearBytes(device, newBuffer, newRecord, kNewOffset, expected);
        Check(device.WriteBuffer(upload, kPatchSource, patch));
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
        const auto mapping = Take(device.MapReadback(buffer, record));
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
        auto texture = Take(device.CreateTexture(kTransferTarget));
        const auto footprint = Take(device.GetCopyFootprint(kTransferTarget, kRowAlignment));
        const rhi::BufferImageLayout uploadLayout{footprint.offsetAlignment,
                                                  footprint.rowPitchBytes};
        const rhi::BufferImageLayout readbackLayout{uint64_t{2} * footprint.offsetAlignment,
                                                    footprint.rowPitchBytes};
        origo::core::Require(uploadLayout.offsetBytes &&
                                 footprint.rowPitchBytes > kTransferRowBytes,
                             "Expected a nonzero offset and padded rows");
        const rhi::BufferDesc uploadDesc{uploadLayout.offsetBytes + footprint.sizeBytes,
                                         MemoryUsage::Upload, BufferUsage::CopySource};
        auto original = Take(device.CreateBuffer(uploadDesc));
        auto replacement = Take(device.CreateBuffer(uploadDesc));
        auto firstResult =
            Take(device.CreateReadbackBuffer(readbackLayout.offsetBytes + footprint.sizeBytes));
        auto finalResult =
            Take(device.CreateReadbackBuffer(readbackLayout.offsetBytes + footprint.sizeBytes));
        const auto before = MakeTexturePayload(footprint, 13);
        const auto after = MakeTexturePayload(footprint, 151);
        Check(device.WriteBuffer(original.GetHandle(), uploadLayout.offsetBytes, before));
        Check(device.WriteBuffer(replacement.GetHandle(), uploadLayout.offsetBytes, after));
        const auto target = texture.GetHandle();
        const rhi::TextureTransition toSource{ImageLayout::CopyDestination, ImageLayout::CopySource,
                                              kCopyWrite, kCopyRead};

        auto& queue = device.GetGraphicsQueue();
        auto first = Take(queue.Begin());
        Check(first.Barrier(
            target, {ImageLayout::Undefined, ImageLayout::CopyDestination, kNoAccess, kCopyWrite}));
        Check(first.CopyBufferToTexture(original.GetHandle(), target, uploadLayout));
        Check(first.Barrier(target, toSource));
        const auto firstRecord = Copy(first, target, firstResult.GetHandle(), readbackLayout);
        Wait(queue, Take(queue.Submit(std::move(first))));
        CheckTexturePayload(device, firstResult.GetHandle(), firstRecord, readbackLayout, before);

        auto producer = Take(queue.Begin());
        Check(producer.Barrier(target, {ImageLayout::CopySource, ImageLayout::CopyDestination,
                                        kCopyRead, kCopyWrite}));
        Check(producer.CopyBufferToTexture(original.GetHandle(), target, uploadLayout));
        Check(producer.Barrier(target, {ImageLayout::CopyDestination, ImageLayout::CopyDestination,
                                        kCopyWrite, kCopyWrite}));
        Check(producer.CopyBufferToTexture(replacement.GetHandle(), target, uploadLayout));
        const auto produced = Take(queue.Submit(std::move(producer)));

        // The consumer inherits the producer's layout and submits on the same queue.
        auto consumer = Take(queue.Begin());
        Check(consumer.Barrier(target, toSource));
        const auto finalRecord = Copy(consumer, target, finalResult.GetHandle(), readbackLayout);
        const auto consumed = Take(queue.Submit(std::move(consumer)));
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
        auto texture = Take(device.CreateTexture(desc));
        const auto footprint = Take(device.GetCopyFootprint(desc, kRowAlignment));
        const rhi::BufferImageLayout layout{0, footprint.rowPitchBytes};
        auto upload = Take(device.CreateBuffer(
            {footprint.sizeBytes, rhi::MemoryUsage::Upload, rhi::BufferUsage::CopySource}));
        auto readback = Take(device.CreateReadbackBuffer(footprint.sizeBytes));
        const auto payload = MakeTexturePayload(footprint, 37);
        Check(device.WriteBuffer(upload.GetHandle(), 0, payload));
        auto buffer = Take(device.CreateBuffer(
            {256, rhi::MemoryUsage::GpuOnly,
             rhi::BufferUsage::CopyDestination | rhi::BufferUsage::ShaderRead |
                 rhi::BufferUsage::ConstantBuffer | rhi::BufferUsage::ShaderReadWrite}));
        const auto image = texture.GetHandle();
        const auto data = buffer.GetHandle();
        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        Check(list.Barrier(
            image, {ImageLayout::Undefined, ImageLayout::CopyDestination, kNoAccess, kCopyWrite}));
        Check(list.CopyBufferToTexture(upload.GetHandle(), image, layout));
        Check(list.Barrier(image, {ImageLayout::CopyDestination, ImageLayout::ShaderReadOnly,
                                   kCopyWrite, sampled}));
        Check(list.Barrier(
            image, {ImageLayout::ShaderReadOnly, ImageLayout::ShaderReadOnly, sampled, sampled}));
        Check(list.Barrier(image, {ImageLayout::ShaderReadOnly, ImageLayout::CopyDestination,
                                   sampled, kCopyWrite}));
        Check(list.Barrier(
            image, {ImageLayout::CopyDestination, ImageLayout::CopySource, kCopyWrite, kCopyRead}));
        const auto record = Copy(list, image, readback.GetHandle(), layout);
        Check(list.CopyBuffer(upload.GetHandle(), data, {0, 0, 256}));
        Check(list.Barrier(data, kCopyWrite, sampled));
        constexpr AccessScope computePixel{
            PipelineStage::ComputeShader | PipelineStage::FragmentShader, Access::ShaderRead};
        constexpr AccessScope computeVertex{
            PipelineStage::ComputeShader | PipelineStage::VertexShader, Access::ConstantRead};
        Check(list.Barrier(data, sampled, computeVertex));
        Check(list.Barrier(data, computeVertex, computePixel));
        Check(list.Barrier(data, computePixel, constant));
        const auto illegal = list.Barrier(data, {stages, Access::ShaderReadWrite}, sampled);
        origo::core::Require(illegal && illegal->kind == rhi::RhiErrorKind::InvalidUsage,
                             "mixed shader stages accepted unordered writes");
        Check(list.Barrier(data, constant, kCopyWrite));
        Wait(queue, Take(queue.Submit(std::move(list))));
        CheckTexturePayload(device, readback.GetHandle(), record, layout, payload);
    }

    void CheckTextureDiscardOrder(rhi::Device& device)
    {
        auto desc = kTransferTarget;
        desc.usage = desc.usage | rhi::TextureUsage::ColorAttachment;
        auto texture = Take(device.CreateTexture(desc));
        const auto target = texture.GetHandle();
        const auto footprint = Take(device.GetCopyFootprint(desc, kRowAlignment));
        const rhi::BufferImageLayout layout{footprint.offsetAlignment, footprint.rowPitchBytes};
        const auto size = layout.offsetBytes + footprint.sizeBytes;
        auto upload = Take(
            device.CreateBuffer({size, rhi::MemoryUsage::Upload, rhi::BufferUsage::CopySource}));
        auto readback = Take(device.CreateReadbackBuffer(size));
        const auto payload = MakeTexturePayload(footprint, 73);
        Check(device.WriteBuffer(upload.GetHandle(), layout.offsetBytes, payload));

        auto& queue = device.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        Check(list.Barrier(target, {ImageLayout::Undefined, ImageLayout::ColorAttachment, kNoAccess,
                                    kColorWrite}));
        Check(list.BeginRendering(target, {1.0f, 0.0f, 0.0f, 1.0f}));
        Check(list.EndRendering());

        constexpr AccessScope kColorOrder{PipelineStage::ColorAttachmentOutput, Access::None};
        constexpr rhi::TextureTransition kColorDependency{
            ImageLayout::ColorAttachment, ImageLayout::ColorAttachment, kColorWrite, kColorWrite};
        // A discard can still conflict with earlier writes in Vulkan. Make the clear's writes
        // available separately from the discard barrier's execution-only source scope.
        Check(list.Barrier(target, kColorDependency));
        Check(list.Barrier(target, {ImageLayout::Undefined, ImageLayout::CopyDestination,
                                    kColorOrder, kCopyWrite}));
        Check(list.CopyBufferToTexture(upload.GetHandle(), target, layout));
        Check(list.Barrier(target, {ImageLayout::CopyDestination, ImageLayout::CopySource,
                                    kCopyWrite, kCopyRead}));
        const auto record = Copy(list, target, readback.GetHandle(), layout);
        Wait(queue, Take(queue.Submit(std::move(list))));
        CheckTexturePayload(device, readback.GetHandle(), record, layout, payload);
    }

    void CheckDevice(rhi::Device& device)
    {
        {
            auto target = Take(device.CreateTexture(kTarget));
            const auto footprint = Take(device.GetCopyFootprint(kTarget, kRowAlignment));
            CheckReadback(device, target.GetHandle(), footprint);
            CheckRetirement(device, target, footprint);
        }
        Check(std::move(device).Shutdown());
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
            auto owned = Take(device.CreateBuffer(desc));
            const auto saved = Take(device.GetBufferDesc(owned.GetHandle()));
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
            auto owned = Take(device.CreateTexture(desc));
            const auto saved = Take(device.GetTextureDesc(owned.GetHandle()));
            origo::core::Require(saved.width == desc.width && saved.height == desc.height &&
                                     saved.format == desc.format && saved.usage == usage &&
                                     saved.debugName == desc.debugName,
                                 "Texture description differs from its creation fields");
        }
    }

    void CheckDeviceIdentity(rhi::Instance& instance, rhi::AdapterId adapter, rhi::Device& device)
    {
        auto source = Take(device.CreateTexture(kTarget));
        auto other = Take(instance.CreateDevice(adapter, {}));
        auto target = Take(other.CreateTexture(kTarget));
        RequireUsageError(other.GetTextureDesc(source.GetHandle()),
                          "A second device on the same adapter accepted a foreign handle");
        auto& queue = other.GetGraphicsQueue();
        auto list = Take(queue.Begin());
        const auto invalid = list.BeginRendering(source.GetHandle(), {1.0f, 0.0f, 0.0f, 1.0f});
        origo::core::Require(invalid && invalid->kind == rhi::RhiErrorKind::InvalidUsage,
                             "A second device on the same adapter recorded with a foreign handle");
        origo::core::Require(!Take(queue.Cancel(std::move(list))),
                             "Unused reservation was submitted");
        origo::core::Require(Take(other.GetTextureDesc(target.GetHandle())).width == kTarget.width,
                             "The new device rejected its own handle");
        target.Reset();
        Check(std::move(other).Shutdown());
    }
}

int main(int argc, char** argv)
{
    try
    {
        rhi::InstanceDesc desc;
        desc.backend = ORIGO_RHI_HAS_VULKAN ? rhi::BackendKind::Vulkan : rhi::BackendKind::D3D12;
        enum class Scenario
        {
            Readback,
            Linear,
            TextureTransfer,
            ShaderBarriers
        };
        auto scenario = Scenario::Readback;
        std::optional<rhi::AdapterRequest> adapter;
        for (int index = 1; index < argc; ++index)
        {
            const std::string_view arg = argv[index];
            if (arg == "--d3d12")
            {
                desc.backend = rhi::BackendKind::D3D12;
            }
            else if (arg == "--linear")
            {
                scenario = Scenario::Linear;
            }
            else if (arg == "--texture-transfer")
            {
                scenario = Scenario::TextureTransfer;
            }
            else if (arg == "--shader-barriers")
            {
                scenario = Scenario::ShaderBarriers;
            }
            else if (arg == "--adapter" && index + 1 < argc)
            {
                adapter = rhi::ParseAdapterRequest(argv[++index]);
                origo::core::Require(adapter.has_value(),
                                     "Expected an adapter UUID or luid:<16 hex digits>");
            }
            else
            {
                throw std::runtime_error(
                    "Usage: origo-rhi-readback-tests [--d3d12] "
                    "[--linear|--texture-transfer|--shader-barriers] [--adapter ID]");
            }
        }
        auto instance = Take(rhi::Instance::Create(desc));
        std::optional<rhi::BindlessDesc> bindless;
        if (scenario == Scenario::ShaderBarriers)
        {
            bindless = rhi::BindlessDesc{2, 4};
        }
        auto selection =
            rhi::SelectAdapters(Take(instance.EnumerateAdapters({.bindless = bindless})), adapter);
        size_t tested = 0;
        for (const auto index : selection.attempts)
        {
            const auto& candidate = selection.candidates[index];
            auto created = instance.CreateDevice(candidate.id, {.bindless = bindless});
            if (std::holds_alternative<rhi::AdapterRejection>(created))
            {
                continue;
            }
            std::cout << "Adapter: " << candidate.adapter.name << std::endl;
            auto device = Take(std::move(created));
            if (scenario == Scenario::Linear)
            {
                CheckLinearReadback(device);
                Check(std::move(device).Shutdown());
                std::cout << "Linear staging, barriers and readback: passed\n";
            }
            else if (scenario == Scenario::TextureTransfer)
            {
                CheckTextureTransfer(device);
                CheckTextureDiscardOrder(device);
                Check(std::move(device).Shutdown());
            }
            else if (scenario == Scenario::ShaderBarriers)
            {
                CheckShaderBarriers(device);
                Check(std::move(device).Shutdown());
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
            std::cout << error.message << '\n';
            return static_cast<int>(origo::rhi::tests::ExitCode::NoAdapter);
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
