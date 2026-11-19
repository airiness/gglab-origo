#include "OffscreenTarget.h"

#include "VulkanAdapters.h"

#include <algorithm>
#include <cstring>
#include <format>

namespace origo::rhi::vulkan
{
    namespace
    {
        constexpr VkExtent2D kExtent{OffscreenReadback::kWidth, OffscreenReadback::kHeight};
        constexpr VkImageSubresourceRange kColorRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        constexpr uint64_t kWaitTimeoutNs = 5'000'000'000;
        static_assert(sizeof(OffscreenReadback::pixels) == kExtent.width * kExtent.height * 4);

        std::optional<RhiError>
        AllocateMemory(VkDevice device, const VkPhysicalDeviceMemoryProperties& properties,
                       const VkMemoryRequirements& requirements, VkMemoryPropertyFlags required,
                       const VkMemoryDedicatedAllocateInfo& resource, VkDeviceMemory& memory)
        {
            auto type = FindMemoryType(properties, requirements.memoryTypeBits, required);
            const char* purpose = resource.image ? "offscreen color image" : "readback buffer";
            if (!type)
            {
                return RhiError{"select memory type", purpose, {}};
            }
            VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            info.pNext = &resource;
            info.allocationSize = requirements.size;
            info.memoryTypeIndex = *type;
            VkDeviceMemory allocation;
            if (auto result = vkAllocateMemory(device, &info, nullptr, &allocation);
                result != VK_SUCCESS)
            {
                return RhiError{"vkAllocateMemory", purpose, result};
            }
            memory = allocation;
            return {};
        }

        void TransitionImage(VkCommandBuffer commands, VkImage image, VkImageLayout oldLayout,
                             VkImageLayout newLayout, VkPipelineStageFlags2 srcStage,
                             VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
                             VkAccessFlags2 dstAccess)
        {
            VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            barrier.srcStageMask = srcStage;
            barrier.srcAccessMask = srcAccess;
            barrier.dstStageMask = dstStage;
            barrier.dstAccessMask = dstAccess;
            barrier.oldLayout = oldLayout;
            barrier.newLayout = newLayout;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange = kColorRange;
            VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dependency.imageMemoryBarrierCount = 1;
            dependency.pImageMemoryBarriers = &barrier;
            vkCmdPipelineBarrier2(commands, &dependency);
        }

        void RecordAttachmentClear(VkCommandBuffer commands, VkImageView view, VkExtent2D extent,
                                   const std::array<float, 4>& color)
        {
            VkRenderingAttachmentInfo attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            attachment.imageView = view;
            attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            std::ranges::copy(color, attachment.clearValue.color.float32);
            VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
            rendering.renderArea.extent = extent;
            rendering.layerCount = 1;
            rendering.colorAttachmentCount = 1;
            rendering.pColorAttachments = &attachment;
            vkCmdBeginRendering(commands, &rendering);
            vkCmdEndRendering(commands);
        }
    }

    OffscreenTarget::~OffscreenTarget()
    {
        vkDestroyCommandPool(m_Device, m_CommandPool, nullptr);
        vkDestroySemaphore(m_Device, m_Timeline, nullptr);
        vkDestroyImageView(m_Device, m_View, nullptr);
        vkDestroyImage(m_Device, m_Image, nullptr);
        vkFreeMemory(m_Device, m_ImageMemory, nullptr);
        vkDestroyBuffer(m_Device, m_Buffer, nullptr);
        vkFreeMemory(m_Device, m_BufferMemory, nullptr);
    }

    VkResult OffscreenTarget::DrainPendingWork()
    {
        if (m_SubmissionState == SubmissionState::Submitted)
        {
            return WaitForCompletion();
        }
        // A failed submit may have no timeline signal to wait for.
        return m_SubmissionState == SubmissionState::Unknown ? vkDeviceWaitIdle(m_Device)
                                                             : VK_SUCCESS;
    }

    std::optional<RhiError>
    OffscreenTarget::CreateColorAttachment(const VkPhysicalDeviceMemoryProperties& properties)
    {
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = VK_FORMAT_R8G8B8A8_UNORM;
        image.extent = {kExtent.width, kExtent.height, 1};
        image.mipLevels = 1;
        image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VkResult result = vkCreateImage(m_Device, &image, nullptr, &m_Image);
        if (result != VK_SUCCESS)
        {
            m_Image = VK_NULL_HANDLE;
            return RhiError{"vkCreateImage", "offscreen color image", result};
        }
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(m_Device, m_Image, &requirements);
        VkMemoryDedicatedAllocateInfo colorAllocation{
            VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        colorAllocation.image = m_Image;
        if (auto error = AllocateMemory(m_Device, properties, requirements, 0, colorAllocation,
                                        m_ImageMemory))
        {
            return error;
        }
        result = vkBindImageMemory(m_Device, m_Image, m_ImageMemory, 0);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkBindImageMemory", "offscreen color image", result};
        }
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = m_Image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = image.format;
        view.subresourceRange = kColorRange;
        result = vkCreateImageView(m_Device, &view, nullptr, &m_View);
        if (result != VK_SUCCESS)
        {
            m_View = VK_NULL_HANDLE;
            return RhiError{"vkCreateImageView", "offscreen color attachment", result};
        }

        return {};
    }

    std::optional<RhiError>
    OffscreenTarget::CreateReadbackBuffer(const VkPhysicalDeviceMemoryProperties& properties)
    {
        VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        buffer.size = sizeof(OffscreenReadback::pixels);
        buffer.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VkResult result = vkCreateBuffer(m_Device, &buffer, nullptr, &m_Buffer);
        if (result != VK_SUCCESS)
        {
            m_Buffer = VK_NULL_HANDLE;
            return RhiError{"vkCreateBuffer", "readback buffer", result};
        }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(m_Device, m_Buffer, &requirements);
        VkMemoryDedicatedAllocateInfo readbackAllocation{
            VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        readbackAllocation.buffer = m_Buffer;
        if (auto error = AllocateMemory(m_Device, properties, requirements,
                                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, readbackAllocation,
                                        m_BufferMemory))
        {
            return error;
        }
        result = vkBindBufferMemory(m_Device, m_Buffer, m_BufferMemory, 0);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkBindBufferMemory", "readback buffer", result};
        }

        return {};
    }

    std::optional<RhiError> OffscreenTarget::Initialize(VkPhysicalDevice gpu,
                                                        uint32_t queueFamilyIndex)
    {
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(gpu, &properties);
        if (auto error = CreateColorAttachment(properties))
        {
            return error;
        }
        if (auto error = CreateReadbackBuffer(properties))
        {
            return error;
        }

        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.queueFamilyIndex = queueFamilyIndex;
        VkResult result = vkCreateCommandPool(m_Device, &pool, nullptr, &m_CommandPool);
        if (result != VK_SUCCESS)
        {
            m_CommandPool = VK_NULL_HANDLE;
            return RhiError{"vkCreateCommandPool", "offscreen graphics queue", result};
        }
        VkCommandBufferAllocateInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commands.commandPool = m_CommandPool;
        commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commands.commandBufferCount = 1;
        result = vkAllocateCommandBuffers(m_Device, &commands, &m_Commands);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkAllocateCommandBuffers", "offscreen clear and copy", result};
        }
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        semaphore.pNext = &type;
        result = vkCreateSemaphore(m_Device, &semaphore, nullptr, &m_Timeline);
        if (result != VK_SUCCESS)
        {
            m_Timeline = VK_NULL_HANDLE;
            return RhiError{"vkCreateSemaphore", "graphics timeline", result};
        }
        return {};
    }

    std::optional<RhiError>
    OffscreenTarget::RecordClearAndCopy(const std::array<float, 4>& clearColor)
    {
        VkResult result = vkResetCommandPool(m_Device, m_CommandPool, 0);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkResetCommandPool", "offscreen clear and copy", result};
        }
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        result = vkBeginCommandBuffer(m_Commands, &begin);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkBeginCommandBuffer", "offscreen clear and copy", result};
        }

        const bool firstUse = m_SubmittedValue == 0;
        TransitionImage(m_Commands, m_Image,
                        firstUse ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        firstUse ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_COPY_BIT,
                        firstUse ? VK_ACCESS_2_NONE : VK_ACCESS_2_TRANSFER_READ_BIT,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        RecordAttachmentClear(m_Commands, m_View, kExtent, clearColor);
        TransitionImage(m_Commands, m_Image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
                        VK_ACCESS_2_TRANSFER_READ_BIT);

        // Zero buffer offsets and strides pack the RGBA8 rows consecutively.
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {kExtent.width, kExtent.height, 1};
        vkCmdCopyImageToBuffer(m_Commands, m_Image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_Buffer,
                               1, &copy);
        VkMemoryBarrier2 hostRead{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        hostRead.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        hostRead.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        hostRead.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        hostRead.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.memoryBarrierCount = 1;
        dependency.pMemoryBarriers = &hostRead;
        vkCmdPipelineBarrier2(m_Commands, &dependency);

        result = vkEndCommandBuffer(m_Commands);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkEndCommandBuffer", "offscreen clear and copy", result};
        }
        return {};
    }

    std::optional<RhiError> OffscreenTarget::Submit(VkQueue queue)
    {
        VkCommandBufferSubmitInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        commands.commandBuffer = m_Commands;
        VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        signal.semaphore = m_Timeline;
        signal.value = m_SubmittedValue + 1;
        signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        submit.commandBufferInfoCount = 1;
        submit.pCommandBufferInfos = &commands;
        submit.signalSemaphoreInfoCount = 1;
        submit.pSignalSemaphoreInfos = &signal;
        const VkResult result = vkQueueSubmit2(queue, 1, &submit, VK_NULL_HANDLE);
        if (result != VK_SUCCESS)
        {
            // OOM leaves the submission untouched. Other failures can leave its state unknown.
            if (result != VK_ERROR_OUT_OF_HOST_MEMORY && result != VK_ERROR_OUT_OF_DEVICE_MEMORY)
            {
                m_SubmissionState = SubmissionState::Unknown;
            }
            return RhiError{"vkQueueSubmit2", "offscreen clear and copy", result};
        }
        m_SubmittedValue = signal.value;
        m_SubmissionState = SubmissionState::Submitted;
        return {};
    }

    VkResult OffscreenTarget::WaitForCompletion()
    {
        VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wait.semaphoreCount = 1;
        wait.pSemaphores = &m_Timeline;
        wait.pValues = &m_SubmittedValue;
        const VkResult result = vkWaitSemaphores(m_Device, &wait, kWaitTimeoutNs);
        if (result == VK_SUCCESS)
        {
            m_SubmissionState = SubmissionState::Idle;
        }
        return result;
    }

    std::variant<OffscreenReadback, RhiError> OffscreenTarget::ReadPixels() const
    {
        void* mapped;
        VkResult result = vkMapMemory(m_Device, m_BufferMemory, 0, VK_WHOLE_SIZE, 0, &mapped);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkMapMemory", "completed readback buffer", result};
        }
        // The whole dedicated allocation covers the last non-coherent atom as well.
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = m_BufferMemory;
        range.size = VK_WHOLE_SIZE;
        result = vkInvalidateMappedMemoryRanges(m_Device, 1, &range);
        if (result != VK_SUCCESS)
        {
            vkUnmapMemory(m_Device, m_BufferMemory);
            return RhiError{"vkInvalidateMappedMemoryRanges", "completed readback buffer", result};
        }
        OffscreenReadback readback;
        readback.graphicsTimelineValue = m_SubmittedValue;
        std::memcpy(readback.pixels.data(), mapped, sizeof(readback.pixels));
        vkUnmapMemory(m_Device, m_BufferMemory);
        return readback;
    }

    std::variant<OffscreenReadback, RhiError>
    OffscreenTarget::ClearAndReadBack(VkQueue queue, const std::array<float, 4>& clearColor)
    {
        if (m_SubmissionState != SubmissionState::Idle)
        {
            return RhiError{
                "clear and readback", "previous graphics submission is still outstanding", {}};
        }
        if (auto error = RecordClearAndCopy(clearColor))
        {
            return *error;
        }
        if (auto error = Submit(queue))
        {
            return *error;
        }
        if (auto result = WaitForCompletion(); result != VK_SUCCESS)
        {
            return RhiError{"vkWaitSemaphores",
                            std::format("graphics timeline {}", m_SubmittedValue), result};
        }
        return ReadPixels();
    }
}
