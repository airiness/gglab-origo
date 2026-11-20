#include "Swapchain.h"

#include <algorithm>
#include <limits>

namespace origo::rhi::vulkan
{
    Swapchain::Swapchain(VkDevice device, VkExtent2D extent, std::string_view formatName)
        : m_Device(device), m_Extent(extent), m_FormatName(formatName)
    {
    }

    Swapchain::~Swapchain()
    {
        for (const auto& image : m_Images)
        {
            vkDestroySemaphore(m_Device, image.readyToPresent, nullptr);
            vkDestroyImageView(m_Device, image.view, nullptr);
        }
        vkDestroySwapchainKHR(m_Device, m_Handle, nullptr);
    }

    std::variant<std::unique_ptr<Swapchain>, RhiError>
    Swapchain::Create(VkDevice device, VkSurfaceKHR surface, const SwapchainSupport& support,
                      VkExtent2D clientExtent, const Swapchain* previous)
    {
        const auto& caps = support.capabilities;
        auto extent = caps.currentExtent;
        if (extent.width == std::numeric_limits<uint32_t>::max())
        {
            extent.width = std::clamp(clientExtent.width, caps.minImageExtent.width,
                                      caps.maxImageExtent.width);
            extent.height = std::clamp(clientExtent.height, caps.minImageExtent.height,
                                       caps.maxImageExtent.height);
        }
        if (!extent.width || !extent.height)
        {
            return RhiError{"create swapchain", "window has an empty drawable extent", {}};
        }
        VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        info.surface = surface;
        info.minImageCount = std::max(caps.minImageCount, 2u);
        if (caps.maxImageCount != 0)
        {
            info.minImageCount = std::min(info.minImageCount, caps.maxImageCount);
        }
        info.imageFormat = support.format;
        info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        info.imageExtent = extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.preTransform = caps.currentTransform;
        const auto alphaModes = caps.supportedCompositeAlpha;
        // Prefer opaque (the low bit), otherwise use the first supported mode.
        info.compositeAlpha =
            static_cast<VkCompositeAlphaFlagBitsKHR>(alphaModes & (0u - alphaModes));
        info.presentMode = VK_PRESENT_MODE_FIFO_KHR; // Required by Vulkan for window surfaces.
        // Step 0 only draws each color once, even when parts of the window are hidden.
        info.clipped = VK_FALSE;
        info.oldSwapchain = previous ? previous->m_Handle : VK_NULL_HANDLE;

        auto swapchain =
            std::unique_ptr<Swapchain>(new Swapchain(device, extent, support.formatName));
        VkSwapchainKHR handle = VK_NULL_HANDLE;
        if (const auto result = vkCreateSwapchainKHR(device, &info, nullptr, &handle);
            result != VK_SUCCESS)
        {
            return RhiError{"vkCreateSwapchainKHR", "window surface", result};
        }
        swapchain->m_Handle = handle;
        if (auto error = swapchain->CreateImages(support.format))
        {
            return *error;
        }
        return swapchain;
    }

    std::optional<RhiError> Swapchain::CreateImages(VkFormat format)
    {
        uint32_t count = 0;
        auto result = vkGetSwapchainImagesKHR(m_Device, m_Handle, &count, nullptr);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkGetSwapchainImagesKHR", "window swapchain", result};
        }
        if (count == 0)
        {
            return RhiError{"vkGetSwapchainImagesKHR", "window swapchain has no images", {}};
        }
        // A generation's image count stays fixed from creation to destruction.
        std::vector<VkImage> handles(count);
        result = vkGetSwapchainImagesKHR(m_Device, m_Handle, &count, handles.data());
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkGetSwapchainImagesKHR", "window swapchain", result};
        }
        m_Images.reserve(count);
        for (uint32_t index = 0; index < count; ++index)
        {
            auto& image = m_Images.emplace_back(Image{handles[index]});
            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image = image.image;
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = format;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView createdView = VK_NULL_HANDLE;
            result = vkCreateImageView(m_Device, &view, nullptr, &createdView);
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkCreateImageView", "swapchain color attachment", result};
            }
            image.view = createdView;

            // The next acquire wait for this image orders reuse after the previous present.
            VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VkSemaphore readyToPresent = VK_NULL_HANDLE;
            result = vkCreateSemaphore(m_Device, &semaphore, nullptr, &readyToPresent);
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkCreateSemaphore", "swapchain image present wait", result};
            }
            image.readyToPresent = readyToPresent;
        }
        return {};
    }

    uint32_t Swapchain::GetImageCount() const
    {
        return static_cast<uint32_t>(m_Images.size());
    }

    const Swapchain::Image& Swapchain::GetImage(uint32_t imageIndex) const
    {
        return m_Images[imageIndex];
    }

    VkResult Swapchain::Acquire(uint64_t timeoutNs, VkSemaphore acquired, VkFence fence,
                                uint32_t& imageIndex) const
    {
        return vkAcquireNextImageKHR(m_Device, m_Handle, timeoutNs, acquired, fence, &imageIndex);
    }

    VkResult Swapchain::Present(VkQueue queue, uint32_t imageIndex) const
    {
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &GetImage(imageIndex).readyToPresent;
        present.swapchainCount = 1;
        present.pSwapchains = &m_Handle;
        present.pImageIndices = &imageIndex;
        return vkQueuePresentKHR(queue, &present);
    }
}
