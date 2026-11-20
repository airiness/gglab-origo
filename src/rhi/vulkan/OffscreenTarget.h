#pragma once

#include <origo/rhi/OffscreenDevice.h>

#include <vulkan/vulkan.h>

namespace origo::rhi::vulkan
{
    class OffscreenTarget
    {
    public:
        explicit OffscreenTarget(VkDevice device) : m_Device(device) {}
        OffscreenTarget(const OffscreenTarget&) = delete;
        OffscreenTarget& operator=(const OffscreenTarget&) = delete;
        ~OffscreenTarget();

        [[nodiscard]] std::optional<RhiError> Initialize(VkPhysicalDevice gpu,
                                                         uint32_t queueFamilyIndex);
        [[nodiscard]] std::variant<OffscreenReadback, RhiError>
        ClearAndReadBack(VkQueue queue, const std::array<float, 4>& clearColor);
        [[nodiscard]] VkResult DrainPendingWork();

    private:
        [[nodiscard]] std::optional<RhiError>
        CreateColorAttachment(const VkPhysicalDeviceMemoryProperties& properties);
        [[nodiscard]] std::optional<RhiError>
        CreateReadbackBuffer(const VkPhysicalDeviceMemoryProperties& properties);
        [[nodiscard]] VkResult WaitForCompletion();
        [[nodiscard]] std::optional<RhiError>
        RecordClearAndCopy(const std::array<float, 4>& clearColor);
        [[nodiscard]] std::optional<RhiError> Submit(VkQueue queue);
        [[nodiscard]] std::variant<OffscreenReadback, RhiError> ReadPixels() const;

        VkDevice m_Device;
        VkImage m_Image = VK_NULL_HANDLE;
        VkDeviceMemory m_ImageMemory = VK_NULL_HANDLE;
        VkImageView m_View = VK_NULL_HANDLE;
        VkBuffer m_Buffer = VK_NULL_HANDLE;
        VkDeviceMemory m_BufferMemory = VK_NULL_HANDLE;
        VkCommandPool m_CommandPool = VK_NULL_HANDLE;
        VkCommandBuffer m_Commands = VK_NULL_HANDLE;
        VkSemaphore m_Timeline = VK_NULL_HANDLE;
        uint64_t m_SubmittedValue = 0;
        enum class SubmissionState
        {
            Idle,
            Submitted,
            Unknown
        };
        SubmissionState m_SubmissionState = SubmissionState::Idle;
    };
}
