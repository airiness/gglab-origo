#pragma once

#include "VulkanAdapters.h"

#include <array>
#include <span>
#include <string>

namespace origo::rhi::vulkan
{
    constexpr uint64_t kGraphicsWaitTimeoutNs = 5'000'000'000;

    // The base requirements of every device: Vulkan 1.4, a graphics queue family, timeline
    // semaphores, synchronization2 and dynamic rendering.
    void CheckGraphicsCapabilities(const PhysicalAdapter& gpu, std::vector<std::string>& reasons);
    [[nodiscard]] std::variant<VkDevice, RhiError>
    CreateGraphicsDevice(const PhysicalAdapter& gpu, uint32_t queueFamilyIndex,
                         std::span<const char* const> extensions = {},
                         void* additionalFeatures = nullptr);

    void TransitionColorImage(VkCommandBuffer commands, VkImage image, VkImageLayout oldLayout,
                              VkImageLayout newLayout, VkPipelineStageFlags2 srcStage,
                              VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
                              VkAccessFlags2 dstAccess);
    void RecordAttachmentClear(VkCommandBuffer commands, VkImageView view, VkExtent2D extent,
                               const std::array<float, 4>& color);
    void BeginAttachmentClear(VkCommandBuffer commands, VkImageView view, VkExtent2D extent,
                              const std::array<float, 4>& color);

    struct PresentSync
    {
        VkSemaphore acquired;
        VkSemaphore ready;
    };

    // Queue submit and queue present guarantee no state change for these results.
    [[nodiscard]] inline bool IsDefinitelyNotEnqueued(VkResult result)
    {
        return result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }

    [[nodiscard]] VkResult CreateGraphicsTimeline(VkDevice device, VkSemaphore* timeline);
    [[nodiscard]] VkResult WaitForGraphics(VkDevice device, VkSemaphore timeline, uint64_t value,
                                           uint64_t timeoutNs = kGraphicsWaitTimeoutNs);
    [[nodiscard]] VkResult SubmitGraphics(VkQueue queue, VkCommandBuffer commands,
                                          VkSemaphore timeline, uint64_t value,
                                          std::optional<PresentSync> present = {});
}
