#include "VulkanDevice.h"

#include "VulkanGraphics.h"

#include <algorithm>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        struct NativeScope
        {
            VkPipelineStageFlags2 stage;
            VkAccessFlags2 access;
        };

        std::optional<NativeScope> ToNative(AccessScope scope)
        {
            switch (scope.stage)
            {
            case PipelineStage::None:
                if (scope.access == Access::None)
                {
                    return NativeScope{VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE};
                }
                break;
            case PipelineStage::ColorAttachmentOutput:
                if (scope.access == Access::ColorAttachmentWrite)
                {
                    return NativeScope{VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                       VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
                }
                if (scope.access == Access::None)
                {
                    // Orders a later write after a wait at this stage, such as an acquire.
                    return NativeScope{VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                       VK_ACCESS_2_NONE};
                }
                break;
            case PipelineStage::Copy:
                if (scope.access == Access::CopyRead)
                {
                    return NativeScope{VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
                }
                if (scope.access == Access::CopyWrite)
                {
                    return NativeScope{VK_PIPELINE_STAGE_2_COPY_BIT,
                                       VK_ACCESS_2_TRANSFER_WRITE_BIT};
                }
                break;
            case PipelineStage::Host:
                if (scope.access == Access::HostRead)
                {
                    return NativeScope{VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
                }
                break;
            }
            return {};
        }

        VkImageLayout ToNative(ImageLayout layout)
        {
            switch (layout)
            {
            case ImageLayout::Undefined:
                return VK_IMAGE_LAYOUT_UNDEFINED;
            case ImageLayout::ColorAttachment:
                return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            case ImageLayout::CopySource:
                return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            case ImageLayout::Present:
                return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            }
            return VK_IMAGE_LAYOUT_MAX_ENUM;
        }

        // Swapchain images present but are never copied; offscreen textures are the reverse.
        template <class TextureState>
        bool IsTextureLayout(const TextureState& texture, ImageLayout layout)
        {
            const auto excluded =
                texture.swapchainImage ? ImageLayout::CopySource : ImageLayout::Present;
            return layout != excluded;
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
                    return vulkan::UsageError(operation, "the swapchain image is not acquired");
                }
                if (batch.swapchainTarget && batch.swapchainTarget != texture.get())
                {
                    return vulkan::UsageError(operation,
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
            return vulkan::UsageError(operation, "no pending command list");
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
            return vulkan::UsageError(operation, "command list is in the wrong recording state");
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
            return vulkan::UsageError(operation, "texture does not belong to this device");
        }
        const auto before = ToNative(transition.before);
        const auto after = ToNative(transition.after);
        const auto source = ToNative(transition.source);
        const auto destination = ToNative(transition.destination);
        if (before == VK_IMAGE_LAYOUT_MAX_ENUM || after == VK_IMAGE_LAYOUT_MAX_ENUM ||
            after == VK_IMAGE_LAYOUT_UNDEFINED || !source || !destination ||
            !IsColorTextureAccess(transition.source.access) ||
            !IsColorTextureAccess(transition.destination.access) ||
            !IsTextureLayout(*texture.m_State, transition.before) ||
            !IsTextureLayout(*texture.m_State, transition.after))
        {
            return vulkan::UsageError(operation, "unsupported texture transition");
        }
        auto& batch = queue.batches.back();
        const bool changesLayout = transition.before != transition.after;
        if (changesLayout && batch.swapchainTarget == texture.m_State.get() &&
            batch.swapchainLayout && transition.before != ImageLayout::Undefined &&
            transition.before != *batch.swapchainLayout)
        {
            return vulkan::UsageError(operation, "the old layout disagrees with this batch");
        }
        if (auto error = UseTexture(batch, texture.m_State, operation))
        {
            return error;
        }
        vulkan::TransitionColorImage(queue.Commands(), texture.m_State->image, before, after,
                                     source->stage, source->access, destination->stage,
                                     destination->access);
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
            return vulkan::UsageError(operation, "buffer does not belong to this device");
        }
        auto& state = *buffer.m_State;
        if (state.mapped)
        {
            return vulkan::UsageError(operation, "buffer is mapped");
        }
        const auto nativeSource = ToNative(source);
        const auto nativeDestination = ToNative(destination);
        if (!nativeSource || !nativeDestination || !IsReadbackAccess(source.access) ||
            !IsReadbackAccess(destination.access))
        {
            return vulkan::UsageError(operation, "unsupported readback buffer access scope");
        }
        auto& batch = queue.batches.back();
        batch.Use(buffer.m_State);
        VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
        barrier.srcStageMask = nativeSource->stage;
        barrier.srcAccessMask = nativeSource->access;
        barrier.dstStageMask = nativeDestination->stage;
        barrier.dstAccessMask = nativeDestination->access;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = state.buffer;
        barrier.size = VK_WHOLE_SIZE;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.bufferMemoryBarrierCount = 1;
        dependency.pBufferMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(queue.Commands(), &dependency);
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
            return vulkan::UsageError(operation, "target does not belong to this device");
        }
        auto& batch = queue.batches.back();
        if (target.m_State->swapchainImage &&
            (batch.swapchainTarget != target.m_State.get() ||
             batch.swapchainLayout != ImageLayout::ColorAttachment))
        {
            return vulkan::UsageError(operation,
                                      "transition the acquired image to ColorAttachment first");
        }
        if (auto error = UseTexture(batch, target.m_State, operation))
        {
            return error;
        }
        const auto& desc = target.m_State->desc;
        vulkan::BeginAttachmentClear(queue.Commands(), target.m_State->view,
                                     {desc.width, desc.height}, color);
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
        vkCmdEndRendering(queue.Commands());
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
            return vulkan::UsageError(operation, "copy resources must belong to this device");
        }
        if (source.m_State->swapchainImage)
        {
            return vulkan::UsageError(operation, "swapchain images cannot be copied");
        }
        auto& buffer = *destination.m_State;
        if (buffer.mapped)
        {
            return vulkan::UsageError(operation, "destination buffer is mapped");
        }
        const auto& desc = source.m_State->desc;
        constexpr auto texelBytes = vulkan::kRgba8BytesPerTexel;
        const uint64_t rowBytes = static_cast<uint64_t>(desc.width) * texelBytes;
        if (layout.offsetBytes % texelBytes ||
            !vulkan::IsCopyRowPitch(layout.rowPitchBytes, rowBytes))
        {
            return vulkan::UsageError(operation, "unsupported offset or row pitch");
        }
        const uint64_t size = vulkan::GetCopySize(desc, layout.rowPitchBytes);
        if (layout.offsetBytes > buffer.sizeBytes || size > buffer.sizeBytes - layout.offsetBytes)
        {
            return vulkan::UsageError(operation, "copy layout exceeds the destination buffer");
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

        VkBufferImageCopy copy{};
        copy.bufferOffset = layout.offsetBytes;
        copy.bufferRowLength =
            layout.rowPitchBytes == rowBytes ? 0 : layout.rowPitchBytes / texelBytes;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {desc.width, desc.height, 1};
        vkCmdCopyImageToBuffer(queue.Commands(), source.m_State->image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer.buffer, 1, &copy);
        return ReadbackRecord(buffer.id, serial);
    }
}
