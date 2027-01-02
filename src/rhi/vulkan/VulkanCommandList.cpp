#include "VulkanCommandList.h"

#include "VulkanDevice.h"
#include "VulkanQueue.h"
#include "VulkanResources.h"
#include "VulkanResults.h"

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

        NativeScope ShaderScope(VkPipelineStageFlags2 stage, Access access, bool sampled)
        {
            switch (access)
            {
            case Access::ShaderRead:
                return {stage, sampled ? VK_ACCESS_2_SHADER_SAMPLED_READ_BIT
                                       : VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
            case Access::ShaderReadWrite:
                return {stage,
                        VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
            case Access::ConstantRead:
                return {stage, VK_ACCESS_2_UNIFORM_READ_BIT};
            default:
                return {stage, VK_ACCESS_2_NONE};
            }
        }

        std::optional<NativeScope> ToNative(AccessScope scope, bool sampled = false)
        {
            if (IsShaderReadStages(scope.stage))
            {
                VkPipelineStageFlags2 stages = 0;
                if (core::HasAnyFlags(scope.stage, PipelineStage::MeshShader))
                {
                    stages |= VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT;
                }
                if (core::HasAnyFlags(scope.stage, PipelineStage::VertexShader))
                {
                    stages |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
                }
                if (core::HasAnyFlags(scope.stage, PipelineStage::FragmentShader))
                {
                    stages |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                }
                if (core::HasAnyFlags(scope.stage, PipelineStage::ComputeShader))
                {
                    stages |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
                }
                return ShaderScope(stages, scope.access, sampled);
            }
            switch (scope.stage)
            {
            case PipelineStage::DrawIndirect:
                return NativeScope{VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
                                   VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT};
            case PipelineStage::None:
                if (scope.access == Access::None)
                {
                    return NativeScope{VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE};
                }
                break;
            case PipelineStage::ColorAttachmentOutput:
                if (scope.access == Access::ColorAttachmentReadWrite)
                {
                    return NativeScope{VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                       VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                                           VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
                }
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
            case PipelineStage::DepthTests:
            {
                constexpr auto tests = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                       VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
                const auto access = scope.access == Access::None
                                        ? VK_ACCESS_2_NONE
                                        : VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                              VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                return NativeScope{tests, access};
            }
            case PipelineStage::Host:
                if (scope.access == Access::HostRead)
                {
                    return NativeScope{VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
                }
                break;
            default:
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
            case ImageLayout::DepthAttachment:
                return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            case ImageLayout::CopySource:
                return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            case ImageLayout::CopyDestination:
                return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            case ImageLayout::ShaderReadOnly:
                return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            case ImageLayout::Present:
                return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            }
            return VK_IMAGE_LAYOUT_MAX_ENUM;
        }

        VkAttachmentLoadOp ToNative(AttachmentLoadOp load)
        {
            switch (load)
            {
            case AttachmentLoadOp::Clear:
                return VK_ATTACHMENT_LOAD_OP_CLEAR;
            case AttachmentLoadOp::Load:
                return VK_ATTACHMENT_LOAD_OP_LOAD;
            case AttachmentLoadOp::Discard:
                return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            }
            return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        }

        VkAttachmentStoreOp ToNative(AttachmentStoreOp store)
        {
            return store == AttachmentStoreOp::Store ? VK_ATTACHMENT_STORE_OP_STORE
                                                     : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        }

        VkBufferImageCopy MakeTextureCopyRegion(const TextureDesc& desc, BufferImageLayout layout,
                                                TextureSubresource subresource)
        {
            const auto extent = GetMipExtent(desc, subresource.mip);
            const auto rowBytes = GetRgba8RowBytes(extent.width);
            VkBufferImageCopy copy{};
            copy.bufferOffset = layout.offsetBytes;
            copy.bufferRowLength =
                layout.rowPitchBytes == rowBytes ? 0 : layout.rowPitchBytes / kRgba8BytesPerTexel;
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, subresource.mip, subresource.layer,
                                     1};
            copy.imageExtent = {extent.width, extent.height, 1};
            return copy;
        }
    }

    GraphicsCommands::~GraphicsCommands()
    {
        if (pool && !owner.retainNative)
        {
            vkDestroyCommandPool(owner.device, pool, nullptr);
        }
    }

    std::variant<std::unique_ptr<detail::CommandStorage>, RhiError> GraphicsQueue::CreateStorage()
    {
        auto storage = std::make_unique<GraphicsCommands>(owner);
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.queueFamilyIndex = familyIndex;
        auto result = vkCreateCommandPool(owner.device, &pool, nullptr, &storage->pool);
        if (result != VK_SUCCESS)
        {
            storage->pool = VK_NULL_HANDLE;
            return Error("vkCreateCommandPool", "graphics command storage", result);
        }
        VkCommandBufferAllocateInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commands.commandPool = storage->pool;
        commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commands.commandBufferCount = 1;
        result = vkAllocateCommandBuffers(owner.device, &commands, &storage->commands);
        if (result != VK_SUCCESS)
        {
            return Error("vkAllocateCommandBuffers", "graphics command storage", result);
        }
        return storage;
    }

    std::optional<RhiError> GraphicsCommands::Reset()
    {
        if (const auto result = vkResetCommandPool(owner.device, pool, 0); result != VK_SUCCESS)
        {
            return Error("vkResetCommandPool", "graphics command storage", result);
        }
        return {};
    }

    std::optional<RhiError> GraphicsCommands::Begin()
    {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (const auto result = vkBeginCommandBuffer(commands, &begin); result != VK_SUCCESS)
        {
            return Error("vkBeginCommandBuffer", "graphics command list", result);
        }
        return {};
    }

    std::optional<RhiError> GraphicsCommands::End()
    {
        if (const auto result = vkEndCommandBuffer(commands); result != VK_SUCCESS)
        {
            return Error("vkEndCommandBuffer", "graphics command list", result);
        }
        return {};
    }

    void GraphicsCommands::Barrier(detail::TextureBackend& texture,
                                   const TextureTransition& transition,
                                   TextureSubresourceRange range)
    {
        auto source = ToNative(transition.source, true);
        const auto destination = ToNative(transition.destination, true);
        const auto& image = static_cast<const Image&>(texture);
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
        barrier.subresourceRange = {image.aspect, range.firstMip, range.mipCount, range.firstLayer,
                                    range.layerCount};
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
        barrier.buffer = static_cast<Buffer&>(buffer).buffer;
        barrier.size = VK_WHOLE_SIZE;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.bufferMemoryBarrierCount = 1;
        dependency.pBufferMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(commands, &dependency);
    }

    void GraphicsCommands::BeginRendering(detail::TextureBackend& texture, const TextureDesc& desc,
                                          const ColorAttachmentOps& color,
                                          TextureSubresource target,
                                          const std::optional<detail::DepthTarget>& depth)
    {
        VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        attachment.imageView = static_cast<Image&>(texture).AttachmentView(target);
        attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachment.loadOp = ToNative(color.load);
        attachment.storeOp = ToNative(color.store);
        std::ranges::copy(color.clearColor, attachment.clearValue.color.float32);
        VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
        const auto extent = GetMipExtent(desc, target.mip);
        rendering.renderArea.extent = {extent.width, extent.height};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &attachment;
        VkRenderingAttachmentInfo depthAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        if (depth)
        {
            depthAttachment.imageView =
                static_cast<const Image&>(depth->texture).AttachmentView(depth->subresource);
            depthAttachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            depthAttachment.loadOp = ToNative(depth->load);
            depthAttachment.storeOp = ToNative(depth->store);
            depthAttachment.clearValue.depthStencil = {depth->clearDepth, 0};
            rendering.pDepthAttachment = &depthAttachment;
        }
        vkCmdBeginRendering(commands, &rendering);
    }

    void GraphicsCommands::Dispatch(std::array<uint32_t, 3> groupCount)
    {
        vkCmdDispatch(commands, groupCount[0], groupCount[1], groupCount[2]);
    }

    void GraphicsCommands::SetRasterArea(const Viewport& view, const Scissor& clip)
    {
        const VkViewport viewport{view.x, view.y + view.height, view.width, -view.height, 0, 1};
        const VkRect2D scissor{{static_cast<int32_t>(clip.x), static_cast<int32_t>(clip.y)},
                               {clip.width, clip.height}};
        vkCmdSetViewport(commands, 0, 1, &viewport);
        vkCmdSetScissor(commands, 0, 1, &scissor);
    }

    void GraphicsCommands::Draw(const DrawArguments& arguments)
    {
        SetRasterArea(arguments.viewport, arguments.scissor);
        vkCmdDraw(commands, arguments.vertexCount, arguments.instanceCount, arguments.firstVertex,
                  arguments.firstInstance);
    }

    void GraphicsCommands::EndRendering()
    {
        vkCmdEndRendering(commands);
    }

    void GraphicsCommands::Copy(detail::BufferBackend& source, detail::BufferBackend& destination,
                                BufferCopyRegion region)
    {
        const VkBufferCopy copy{region.sourceOffsetBytes, region.destinationOffsetBytes,
                                region.sizeBytes};
        vkCmdCopyBuffer(commands, static_cast<Buffer&>(source).buffer,
                        static_cast<Buffer&>(destination).buffer, 1, &copy);
    }

    void GraphicsCommands::Copy(detail::BufferBackend& buffer, detail::TextureBackend& texture,
                                const TextureDesc& desc, BufferImageLayout layout,
                                TextureSubresource subresource)
    {
        const auto copy = MakeTextureCopyRegion(desc, layout, subresource);
        vkCmdCopyBufferToImage(commands, static_cast<Buffer&>(buffer).buffer,
                               static_cast<Image&>(texture).image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    }

    void GraphicsCommands::Copy(detail::TextureBackend& texture, const TextureDesc& desc,
                                detail::BufferBackend& buffer, BufferImageLayout layout,
                                TextureSubresource subresource)
    {
        const auto copy = MakeTextureCopyRegion(desc, layout, subresource);
        vkCmdCopyImageToBuffer(commands, static_cast<Image&>(texture).image,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               static_cast<Buffer&>(buffer).buffer, 1, &copy);
    }
}
