#include "RhiState.h"

#include <algorithm>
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
        template <class TextureState>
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

        // A swapchain image is writable only while acquired, and a batch writes at most one.
        template <class Batch, class TextureState>
        std::optional<RhiError> UseTexture(Batch& batch,
                                           const std::shared_ptr<TextureState>& texture,
                                           const char* operation)
        {
            if (texture->swapchainImage)
            {
                if (!texture->acquired)
                {
                    return detail::UsageError(operation, "the swapchain image is not acquired");
                }
                if (batch.swapchainTarget && batch.swapchainTarget != texture.get())
                {
                    return detail::UsageError(operation,
                                              "the batch already writes another swapchain image");
                }
                batch.swapchainTarget = texture.get();
            }
            batch.Use(texture);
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
        auto& state = *m_Queue->m_State;
        state.owner.CheckThread();
        if (state.owner.fault)
        {
            return *state.owner.fault;
        }
        const auto& batch = state.batches.back();
        if (batch.recording != Queue::State::Recording::Open || batch.rendering != insideRendering)
        {
            return detail::UsageError(operation, "command list is in the wrong recording state");
        }
        return {};
    }

    std::optional<RhiError> CommandList::Barrier(const Texture& texture,
                                                 const TextureTransition& transition)
    {
        constexpr const char* operation = "texture barrier";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_State;
        if (!texture.m_State || &texture.m_State->owner != &queue.owner)
        {
            return detail::UsageError(operation, "texture does not belong to this device");
        }
        if (transition.after == ImageLayout::Undefined || !IsAccessScope(transition.source) ||
            !IsAccessScope(transition.destination) ||
            !IsColorTextureAccess(transition.source.access) ||
            !IsColorTextureAccess(transition.destination.access) ||
            !IsTextureLayout(*texture.m_State, transition.before) ||
            !IsTextureLayout(*texture.m_State, transition.after))
        {
            return detail::UsageError(operation, "unsupported texture transition");
        }
        auto& batch = queue.batches.back();
        const bool changesLayout = transition.before != transition.after;
        if (changesLayout && batch.swapchainTarget == texture.m_State.get() &&
            batch.swapchainLayout && transition.before != ImageLayout::Undefined &&
            transition.before != *batch.swapchainLayout)
        {
            return detail::UsageError(operation, "the old layout disagrees with this batch");
        }
        if (auto error = UseTexture(batch, texture.m_State, operation))
        {
            return error;
        }
        queue.Commands().Barrier(*texture.m_State->backend, transition);
        if (texture.m_State->swapchainImage && changesLayout)
        {
            batch.swapchainLayout = transition.after;
        }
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
        auto& queue = *m_Queue->m_State;
        if (!buffer.m_State || &buffer.m_State->owner != &queue.owner)
        {
            return detail::UsageError(operation, "buffer does not belong to this device");
        }
        auto& state = *buffer.m_State;
        if (state.mapped)
        {
            return detail::UsageError(operation, "buffer is mapped");
        }
        if (!IsAccessScope(source) || !IsAccessScope(destination) ||
            !IsReadbackAccess(source.access) || !IsReadbackAccess(destination.access))
        {
            return detail::UsageError(operation, "unsupported readback buffer access scope");
        }
        auto& batch = queue.batches.back();
        batch.Use(buffer.m_State);
        queue.Commands().Barrier(*state.backend, source, destination);
        if (source.access == Access::CopyWrite && destination.access == Access::HostRead &&
            std::ranges::find(batch.readbacks, &state) != batch.readbacks.end())
        {
            state.latestCopy->hostReadBarrier = true;
        }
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
        auto& queue = *m_Queue->m_State;
        if (!target.m_State || &target.m_State->owner != &queue.owner)
        {
            return detail::UsageError(operation, "target does not belong to this device");
        }
        auto& batch = queue.batches.back();
        if (target.m_State->swapchainImage &&
            (batch.swapchainTarget != target.m_State.get() ||
             batch.swapchainLayout != ImageLayout::ColorAttachment))
        {
            return detail::UsageError(operation,
                                      "transition the acquired image to ColorAttachment first");
        }
        if (auto error = UseTexture(batch, target.m_State, operation))
        {
            return error;
        }
        const auto& desc = target.m_State->desc;
        queue.Commands().BeginClear(*target.m_State->backend, desc, color);
        batch.rendering = true;
        return {};
    }

    std::optional<RhiError> CommandList::EndRendering()
    {
        if (auto error = CheckRecording("end rendering", true))
        {
            return error;
        }
        auto& queue = *m_Queue->m_State;
        queue.Commands().EndClear();
        queue.batches.back().rendering = false;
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
        auto& queue = *m_Queue->m_State;
        if (!source.m_State || !destination.m_State || &source.m_State->owner != &queue.owner ||
            &destination.m_State->owner != &queue.owner)
        {
            return detail::UsageError(operation, "copy resources must belong to this device");
        }
        if (source.m_State->swapchainImage)
        {
            return detail::UsageError(operation, "swapchain images cannot be copied");
        }
        auto& buffer = *destination.m_State;
        if (buffer.mapped)
        {
            return detail::UsageError(operation, "destination buffer is mapped");
        }
        const auto& desc = source.m_State->desc;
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
        auto& batch = queue.batches.back();
        batch.Use(source.m_State);
        batch.Use(destination.m_State);
        if (std::ranges::find(batch.readbacks, &buffer) == batch.readbacks.end())
        {
            batch.readbacks.push_back(&buffer);
        }
        const auto serial = ++buffer.copySerial;
        buffer.latestCopy = Buffer::State::Copy{desc, layout, static_cast<size_t>(size), serial};

        queue.Commands().Copy(*source.m_State->backend, desc, *buffer.backend, layout);
        return ReadbackRecord(buffer.id, serial);
    }
}
