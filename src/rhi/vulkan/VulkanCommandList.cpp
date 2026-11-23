#include "VulkanDevice.h"

#include <algorithm>

namespace origo::rhi::vulkan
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
    }

    void GraphicsCommands::Barrier(detail::TextureBackend& texture,
                                   const TextureTransition& transition)
    {
        auto source = ToNative(transition.source);
        const auto destination = ToNative(transition.destination);
        const auto& image = static_cast<const ColorImage&>(texture);
        if (image.borrowed && transition.before == ImageLayout::Undefined &&
            transition.after == ImageLayout::ColorAttachment)
        {
            // The submit waits for acquire at color output, so order the discard after that wait.
            source->stage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        }
        VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        barrier.srcStageMask = source->stage;
        barrier.srcAccessMask = source->access;
        barrier.dstStageMask = destination->stage;
        barrier.dstAccessMask = destination->access;
        barrier.oldLayout = ToNative(transition.before);
        barrier.newLayout = ToNative(transition.after);
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image.image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.imageMemoryBarrierCount = 1;
        dependency.pImageMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(commands, &dependency);
    }

    void GraphicsCommands::Barrier(detail::BufferBackend& buffer, AccessScope source,
                                   AccessScope destination)
    {
        const auto nativeSource = ToNative(source);
        const auto nativeDestination = ToNative(destination);
        VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
        barrier.srcStageMask = nativeSource->stage;
        barrier.srcAccessMask = nativeSource->access;
        barrier.dstStageMask = nativeDestination->stage;
        barrier.dstAccessMask = nativeDestination->access;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = static_cast<ReadbackBuffer&>(buffer).buffer;
        barrier.size = VK_WHOLE_SIZE;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.bufferMemoryBarrierCount = 1;
        dependency.pBufferMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(commands, &dependency);
    }

    void GraphicsCommands::BeginClear(detail::TextureBackend& texture, const TextureDesc& desc,
                                      const std::array<float, 4>& color)
    {
        VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        attachment.imageView = static_cast<ColorImage&>(texture).view;
        attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        std::ranges::copy(color, attachment.clearValue.color.float32);
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        rendering.renderArea.extent = {desc.width, desc.height};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &attachment;
        vkCmdBeginRendering(commands, &rendering);
    }

    void GraphicsCommands::EndClear()
    {
        vkCmdEndRendering(commands);
    }

    void GraphicsCommands::Copy(detail::TextureBackend& texture, const TextureDesc& desc,
                                detail::BufferBackend& buffer, BufferImageLayout layout)
    {
        constexpr auto texelBytes = detail::kRgba8BytesPerTexel;
        const auto rowBytes = static_cast<uint64_t>(desc.width) * texelBytes;
        VkBufferImageCopy copy{};
        copy.bufferOffset = layout.offsetBytes;
        copy.bufferRowLength =
            layout.rowPitchBytes == rowBytes ? 0 : layout.rowPitchBytes / texelBytes;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {desc.width, desc.height, 1};
        vkCmdCopyImageToBuffer(commands, static_cast<ColorImage&>(texture).image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               static_cast<ReadbackBuffer&>(buffer).buffer, 1, &copy);
    }
}
