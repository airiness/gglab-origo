#include "VulkanGraphics.h"

#include <algorithm>
#include <tuple>

namespace origo::rhi::vulkan
{
    void SortGraphicsCandidates(std::vector<PhysicalAdapter>& adapters)
    {
        std::ranges::sort(adapters, {}, [](const PhysicalAdapter& gpu)
                          { return std::tie(gpu.info.kind, gpu.info.deviceUuid); });
    }

    void CheckGraphicsCapabilities(const PhysicalAdapter& gpu, std::vector<std::string>& reasons)
    {
        if (!gpu.info.graphicsQueueFamilyIndex)
        {
            reasons.emplace_back("no graphics queue family");
        }
        const auto version = gpu.info.apiVersion;
        if (version.major < 1 || (version.major == 1 && version.minor < 4))
        {
            reasons.emplace_back("Vulkan 1.4 required");
            return;
        }

        VkPhysicalDeviceVulkan12Features features12{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceVulkan13Features features13{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        features.pNext = &features12;
        features12.pNext = &features13;
        vkGetPhysicalDeviceFeatures2(gpu.handle, &features);
        if (!features12.timelineSemaphore)
        {
            reasons.emplace_back("timelineSemaphore unavailable");
        }
        if (!features13.synchronization2)
        {
            reasons.emplace_back("synchronization2 unavailable");
        }
        if (!features13.dynamicRendering)
        {
            reasons.emplace_back("dynamicRendering unavailable");
        }
    }

    std::variant<VkDevice, RhiError> CreateGraphicsDevice(const PhysicalAdapter& gpu,
                                                          uint32_t queueFamilyIndex,
                                                          std::span<const char* const> extensions,
                                                          void* additionalFeatures)
    {
        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue.queueFamilyIndex = queueFamilyIndex;
        queue.queueCount = 1;
        queue.pQueuePriorities = &priority;

        VkPhysicalDeviceVulkan13Features enabled13{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        enabled13.synchronization2 = VK_TRUE;
        enabled13.dynamicRendering = VK_TRUE;
        enabled13.pNext = additionalFeatures;
        VkPhysicalDeviceVulkan12Features enabled12{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        enabled12.timelineSemaphore = VK_TRUE;
        enabled12.pNext = &enabled13;
        VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        info.pNext = &enabled12;
        info.queueCreateInfoCount = 1;
        info.pQueueCreateInfos = &queue;
        info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        info.ppEnabledExtensionNames = extensions.data();
        VkDevice device = VK_NULL_HANDLE;
        const VkResult result = vkCreateDevice(gpu.handle, &info, nullptr, &device);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkCreateDevice", gpu.info.name, result};
        }
        return device;
    }

    void TransitionColorImage(VkCommandBuffer commands, VkImage image, VkImageLayout oldLayout,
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
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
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

    VkResult CreateGraphicsTimeline(VkDevice device, VkSemaphore* timeline)
    {
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        info.pNext = &type;
        return vkCreateSemaphore(device, &info, nullptr, timeline);
    }

    VkResult WaitForGraphics(VkDevice device, VkSemaphore timeline, uint64_t value,
                             uint64_t timeoutNs)
    {
        VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wait.semaphoreCount = 1;
        wait.pSemaphores = &timeline;
        wait.pValues = &value;
        return vkWaitSemaphores(device, &wait, timeoutNs);
    }

    VkResult SubmitGraphics(VkQueue queue, VkCommandBuffer commands, VkSemaphore timeline,
                            uint64_t value, std::optional<PresentSync> present)
    {
        VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        command.commandBuffer = commands;
        VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        VkSemaphoreSubmitInfo signals[] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO},
                                           {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}};
        signals[0].semaphore = timeline;
        signals[0].value = value;
        signals[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        submit.commandBufferInfoCount = 1;
        submit.pCommandBufferInfos = &command;
        submit.signalSemaphoreInfoCount = 1;
        submit.pSignalSemaphoreInfos = signals;
        if (present)
        {
            wait.semaphore = present->acquired;
            wait.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            submit.waitSemaphoreInfoCount = 1;
            submit.pWaitSemaphoreInfos = &wait;
            signals[1].semaphore = present->ready;
            signals[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            submit.signalSemaphoreInfoCount = 2;
        }
        return vkQueueSubmit2(queue, 1, &submit, VK_NULL_HANDLE);
    }
}
