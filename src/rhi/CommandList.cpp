#include "RhiImpl.h"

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
        template <typename TextureState>
        bool IsTextureLayout(const TextureState& texture, ImageLayout layout)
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

        // A swapchain image is writable only while acquired.
        template <typename QueueState, typename TextureState>
        std::optional<RhiError> UseTexture(QueueState& queue,
                                           const std::shared_ptr<TextureState>& texture,
                                           const char* operation)
        {
            if (!texture->swapchainImage)
            {
                queue.UseResource(texture);
                return {};
            }
            if (!texture->acquired)
            {
                return detail::UsageError(operation, "the swapchain image is not acquired");
            }
            return queue.UseSwapchainImage(texture, operation);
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

    std::optional<RhiError> CommandList::Barrier(const Texture& texture,
                                                 const TextureTransition& transition)
    {
        constexpr const char* operation = "texture barrier";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        if (!texture.m_Impl || &texture.m_Impl->owner != &queue.owner)
        {
            return detail::UsageError(operation, "texture does not belong to this device");
        }
        if (transition.after == ImageLayout::Undefined || !IsAccessScope(transition.source) ||
            !IsAccessScope(transition.destination) ||
            !IsColorTextureAccess(transition.source.access) ||
            !IsColorTextureAccess(transition.destination.access) ||
            !IsTextureLayout(*texture.m_Impl, transition.before) ||
            !IsTextureLayout(*texture.m_Impl, transition.after))
        {
            return detail::UsageError(operation, "unsupported texture transition");
        }
        const auto layout = queue.PendingImageLayout(*texture.m_Impl);
        if (transition.before != transition.after && layout &&
            transition.before != ImageLayout::Undefined && transition.before != *layout)
        {
            return detail::UsageError(operation, "the old layout disagrees with this batch");
        }
        if (auto error = UseTexture(queue, texture.m_Impl, operation))
        {
            return error;
        }
        queue.RecordTextureBarrier(*texture.m_Impl->backend, *texture.m_Impl, transition);
        return {};
    }

    std::optional<RhiError> CommandList::Barrier(Buffer& buffer, AccessScope source,
                                                 AccessScope destination)
    {
        constexpr const char* operation = "buffer barrier";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        if (!buffer.m_Impl || &buffer.m_Impl->owner != &queue.owner)
        {
            return detail::UsageError(operation, "buffer does not belong to this device");
        }
        auto& impl = *buffer.m_Impl;
        if (impl.mapped)
        {
            return detail::UsageError(operation, "buffer is mapped");
        }
        if (!IsAccessScope(source) || !IsAccessScope(destination) ||
            !IsReadbackAccess(source.access) || !IsReadbackAccess(destination.access))
        {
            return detail::UsageError(operation, "unsupported readback buffer access scope");
        }
        queue.RecordBufferBarrier(buffer.m_Impl, source, destination);
        return {};
    }

    std::optional<RhiError> CommandList::BeginRendering(const Texture& target,
                                                        const std::array<float, 4>& color)
    {
        constexpr const char* operation = "begin rendering";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        if (!target.m_Impl || &target.m_Impl->owner != &queue.owner)
        {
            return detail::UsageError(operation, "target does not belong to this device");
        }
        if (target.m_Impl->swapchainImage &&
            queue.PendingImageLayout(*target.m_Impl) != ImageLayout::ColorAttachment)
        {
            return detail::UsageError(operation,
                                      "transition the acquired image to ColorAttachment first");
        }
        if (auto error = UseTexture(queue, target.m_Impl, operation))
        {
            return error;
        }
        queue.RecordBeginRendering(*target.m_Impl->backend, target.m_Impl->desc, color);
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
    CommandList::CopyTextureToBuffer(const Texture& source, Buffer& destination,
                                     BufferImageLayout layout)
    {
        constexpr const char* operation = "copy texture to buffer";
        if (auto error = CheckRecording(operation, false))
        {
            return std::move(*error);
        }
        auto& queue = *m_Queue->m_Impl;
        if (!source.m_Impl || !destination.m_Impl || &source.m_Impl->owner != &queue.owner ||
            &destination.m_Impl->owner != &queue.owner)
        {
            return detail::UsageError(operation, "copy resources must belong to this device");
        }
        if (source.m_Impl->swapchainImage)
        {
            return detail::UsageError(operation, "swapchain images cannot be copied");
        }
        auto& buffer = *destination.m_Impl;
        if (buffer.mapped)
        {
            return detail::UsageError(operation, "destination buffer is mapped");
        }
        const auto& desc = source.m_Impl->desc;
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
        if (layout.offsetBytes > buffer.sizeBytes || size > buffer.sizeBytes - layout.offsetBytes)
        {
            return detail::UsageError(operation, "copy layout exceeds the destination buffer");
        }
        const auto serial =
            queue.RecordReadbackCopy(source.m_Impl, *source.m_Impl->backend, desc,
                                     destination.m_Impl, layout, static_cast<size_t>(size));
        return ReadbackRecord(buffer.id, serial);
    }
}
