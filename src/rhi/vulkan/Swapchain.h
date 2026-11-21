#pragma once

#include <origo/rhi/AdapterInfo.h>

#include <vulkan/vulkan.h>

#include <memory>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

namespace origo::rhi::vulkan
{
    struct SwapchainSupport
    {
        VkSurfaceCapabilitiesKHR capabilities;
        VkFormat format;
        std::string_view formatName;
    };

    [[nodiscard]] bool IsPresentEnqueued(VkResult result);

    // Owns a single generation. The device and surface are borrowed and must outlive it.
    class Swapchain
    {
    public:
        struct Image
        {
            VkImage image;
            VkImageView view = VK_NULL_HANDLE;
            VkSemaphore readyToPresent = VK_NULL_HANDLE;
            VkFence presentFence = VK_NULL_HANDLE;
            bool presentFencePending = false;
            bool wasPresented = false;
        };

        // For a replacement, supply fresh surface capabilities and a non-retired predecessor
        // from the same device and surface. Calling vkCreateSwapchainKHR retires the predecessor
        // even if creation fails. The caller retains ownership and decides when to destroy it.
        [[nodiscard]] static std::variant<std::unique_ptr<Swapchain>, RhiError>
        Create(VkDevice device, VkSurfaceKHR surface, const SwapchainSupport& support,
               VkExtent2D clientExtent, const Swapchain* previous = nullptr,
               bool usePresentFences = false);

        Swapchain(const Swapchain&) = delete;
        Swapchain& operator=(const Swapchain&) = delete;
        // The caller must settle outstanding acquire, graphics and presentation work first.
        ~Swapchain();

        [[nodiscard]] VkExtent2D GetExtent() const { return m_Extent; }
        [[nodiscard]] std::string_view GetFormatName() const { return m_FormatName; }
        [[nodiscard]] uint32_t GetImageCount() const;
        [[nodiscard]] const Image& GetImage(uint32_t imageIndex) const;
        [[nodiscard]] VkResult Acquire(uint64_t timeoutNs, VkSemaphore acquired, VkFence fence,
                                       uint32_t& imageIndex) const;
        [[nodiscard]] VkResult PreparePresent(uint32_t imageIndex, uint64_t timeoutNs);
        [[nodiscard]] VkResult Present(VkQueue queue, uint32_t imageIndex);
        [[nodiscard]] bool HasQueuedPresent() const { return m_HasQueuedPresent; }
        // VK_TIMEOUT means a queued present may still access this generation.
        [[nodiscard]] VkResult WaitForPresents(uint64_t timeoutNs) const;

    private:
        Swapchain(VkDevice device, VkExtent2D extent, std::string_view formatName);
        [[nodiscard]] std::optional<RhiError> CreateImages(VkFormat format, bool usePresentFences);

        VkDevice m_Device;
        VkSwapchainKHR m_Handle = VK_NULL_HANDLE;
        VkExtent2D m_Extent;
        std::string_view m_FormatName;
        std::vector<Image> m_Images;
        bool m_HasQueuedPresent = false;
    };
}
