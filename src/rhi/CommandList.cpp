#include "RhiImpl.h"

#include <limits>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        bool IsAccessScope(AccessScope scope)
        {
            switch (scope.stage)
            {
            case PipelineStage::None:
                return scope.access == Access::None;
            case PipelineStage::ColorAttachmentOutput:
                return scope.access == Access::None || scope.access == Access::ColorAttachmentWrite;
            case PipelineStage::Copy:
                return scope.access == Access::CopyRead || scope.access == Access::CopyWrite;
            case PipelineStage::Host:
                return scope.access == Access::HostRead;
            }
            return false;
        }

        // Swapchain images present but are never copied; offscreen textures are the reverse.
        bool IsTextureLayout(const detail::TextureSlot& texture, ImageLayout layout)
        {
            const auto excluded =
                texture.swapchainImage ? ImageLayout::CopySource : ImageLayout::Present;
            switch (layout)
            {
            case ImageLayout::Undefined:
            case ImageLayout::ColorAttachment:
            case ImageLayout::CopySource:
            case ImageLayout::Present:
                return layout != excluded;
            }
            return false;
        }

        template <typename QueueState>
        std::optional<RhiError> UseTexture(QueueState& queue, detail::TextureSlot& texture,
                                           const char* operation)
        {
            if (texture.swapchainImage)
            {
                return queue.UseSwapchainImage(texture, operation);
            }
            queue.UseResource(texture);
            return {};
        }

        bool IsColorTextureAccess(Access access)
        {
            return access == Access::None || access == Access::ColorAttachmentWrite ||
                   access == Access::CopyRead;
        }

        bool IsReadbackAccess(Access access)
        {
            return access == Access::None || access == Access::CopyWrite ||
                   access == Access::HostRead;
        }
    }

    CommandList::CommandList(CommandList&& other) noexcept
        : m_Queue(std::exchange(other.m_Queue, nullptr))
    {
    }

    CommandList::~CommandList()
    {
        if (m_Queue)
        {
            m_Queue->Abandon();
        }
    }

    std::optional<RhiError> CommandList::CheckRecording(const char* operation,
                                                        bool insideRendering) const
    {
        if (!m_Queue)
        {
            return detail::UsageError(operation, "no pending command list");
        }
        return m_Queue->m_Impl->CheckRecording(operation, insideRendering);
    }

    detail::TextureSlot* CommandList::ResolveTarget(TextureHandle handle,
                                                    const AcquiredImage* image) const
    {
        auto& queue = *m_Queue->m_Impl;
        auto* texture = queue.owner.resources.textures.Find(handle);
        if (!texture || texture->swapchainImage != (image != nullptr))
        {
            return nullptr;
        }
        if (image)
        {
            const auto* swapchain = image->m_Owner;
            if (!swapchain || &swapchain->queue != &queue ||
                !swapchain->Holds(image->m_AcquisitionId, Swapchain::Impl::Stage::Acquired) ||
                swapchain->outstanding->generation != image->m_Generation ||
                swapchain->outstanding->imageIndex != image->m_ImageIndex ||
                swapchain->CurrentImage(image->m_ImageIndex) != handle)
            {
                return nullptr;
            }
        }
        return texture;
    }

    std::optional<RhiError> CommandList::Barrier(TextureHandle texture,
                                                 const TextureTransition& transition)
    {
        return RecordBarrier(texture, nullptr, transition);
    }

    std::optional<RhiError> CommandList::Barrier(const AcquiredImage& image,
                                                 const TextureTransition& transition)
    {
        return RecordBarrier(image.m_Texture, &image, transition);
    }

    std::optional<RhiError> CommandList::RecordBarrier(TextureHandle handle,
                                                       const AcquiredImage* image,
                                                       const TextureTransition& transition)
    {
        constexpr const char* operation = "texture barrier";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        auto* texture = ResolveTarget(handle, image);
        if (!texture)
        {
            return detail::UsageError(operation, "texture handle or acquisition is invalid");
        }
        if (transition.after == ImageLayout::Undefined || !IsAccessScope(transition.source) ||
            !IsAccessScope(transition.destination) ||
            !IsColorTextureAccess(transition.source.access) ||
            !IsColorTextureAccess(transition.destination.access) ||
            !IsTextureLayout(*texture, transition.before) ||
            !IsTextureLayout(*texture, transition.after))
        {
            return detail::UsageError(operation, "unsupported texture transition");
        }
        const auto layout = queue.PendingImageLayout(*texture);
        if (transition.before != transition.after && layout &&
            transition.before != ImageLayout::Undefined && transition.before != *layout)
        {
            return detail::UsageError(operation, "the old layout disagrees with this batch");
        }
        if (auto error = UseTexture(queue, *texture, operation))
        {
            return error;
        }
        queue.RecordTextureBarrier(*texture->backend, *texture, transition);
        return {};
    }

    std::optional<RhiError> CommandList::Barrier(BufferHandle handle, AccessScope source,
                                                 AccessScope destination)
    {
        constexpr const char* operation = "buffer barrier";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        auto* buffer = queue.owner.resources.buffers.Find(handle);
        if (!buffer)
        {
            return detail::UsageError(operation, "buffer handle is invalid");
        }
        if (buffer->mapped)
        {
            return detail::UsageError(operation, "buffer is mapped");
        }
        if (!IsAccessScope(source) || !IsAccessScope(destination) ||
            !IsReadbackAccess(source.access) || !IsReadbackAccess(destination.access))
        {
            return detail::UsageError(operation, "unsupported readback buffer access scope");
        }
        queue.RecordBufferBarrier(*buffer, source, destination);
        return {};
    }

    std::optional<RhiError> CommandList::BeginRendering(TextureHandle target,
                                                        const std::array<float, 4>& color)
    {
        return RecordClear(target, nullptr, color);
    }

    std::optional<RhiError> CommandList::BeginRendering(const AcquiredImage& image,
                                                        const std::array<float, 4>& color)
    {
        return RecordClear(image.m_Texture, &image, color);
    }

    std::optional<RhiError> CommandList::RecordClear(TextureHandle handle,
                                                     const AcquiredImage* image,
                                                     const std::array<float, 4>& color)
    {
        constexpr const char* operation = "begin rendering";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        auto* target = ResolveTarget(handle, image);
        if (!target)
        {
            return detail::UsageError(operation, "texture handle or acquisition is invalid");
        }
        if (target->swapchainImage &&
            queue.PendingImageLayout(*target) != ImageLayout::ColorAttachment)
        {
            return detail::UsageError(operation,
                                      "transition the acquired image to ColorAttachment first");
        }
        if (auto error = UseTexture(queue, *target, operation))
        {
            return error;
        }
        queue.RecordBeginRendering(*target->backend, target->desc, color);
        return {};
    }

    std::optional<RhiError> CommandList::EndRendering()
    {
        if (auto error = CheckRecording("end rendering", true))
        {
            return error;
        }
        m_Queue->m_Impl->RecordEndRendering();
        return {};
    }

    std::variant<ReadbackRecord, RhiError>
    CommandList::CopyTextureToBuffer(TextureHandle source, BufferHandle destination,
                                     BufferImageLayout layout)
    {
        constexpr const char* operation = "copy texture to buffer";
        if (auto error = CheckRecording(operation, false))
        {
            return std::move(*error);
        }
        auto& queue = *m_Queue->m_Impl;
        auto* texture = queue.owner.resources.textures.Find(source);
        auto* buffer = queue.owner.resources.buffers.Find(destination);
        if (!texture || texture->swapchainImage || !buffer)
        {
            return detail::UsageError(operation, "copy resource handle is invalid");
        }
        if (buffer->mapped)
        {
            return detail::UsageError(operation, "destination buffer is mapped");
        }
        if (buffer->copySerial == std::numeric_limits<uint64_t>::max())
        {
            return detail::UsageError(operation, "readback copy serial is exhausted");
        }
        const auto& desc = texture->desc;
        constexpr auto texelBytes = detail::kRgba8BytesPerTexel;
        const uint64_t rowBytes = static_cast<uint64_t>(desc.width) * texelBytes;
        const auto& backend = *queue.owner.backend;
        if (layout.offsetBytes % backend.CopyOffsetAlignment() ||
            layout.rowPitchBytes % backend.CopyRowAlignment() || layout.rowPitchBytes < rowBytes ||
            layout.rowPitchBytes > backend.MaxCopyRowPitch())
        {
            return detail::UsageError(operation, "unsupported offset or row pitch");
        }
        const uint64_t size = detail::GetCopySize(desc, layout.rowPitchBytes);
        if (layout.offsetBytes > buffer->sizeBytes || size > buffer->sizeBytes - layout.offsetBytes)
        {
            return detail::UsageError(operation, "copy layout exceeds the destination buffer");
        }
        const auto serial =
            queue.RecordReadbackCopy(*texture, *buffer, layout, static_cast<size_t>(size));
        return ReadbackRecord(destination, serial);
    }
}
