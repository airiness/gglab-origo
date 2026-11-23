#include "VulkanSwapchainGeneration.h"

#include "VulkanAdapters.h"

#include <algorithm>
#include <limits>

namespace origo::rhi::vulkan
{
    SwapchainGeneration::SwapchainGeneration(VkDevice device, VkExtent2D extent)
        : m_Device(device), m_Extent(extent)
    {
    }

    SwapchainGeneration::~SwapchainGeneration()
    {
        for (const auto& image : m_Images)
        {
            vkDestroyFence(m_Device, image.presentFence, nullptr);
            vkDestroySemaphore(m_Device, image.readyToPresent, nullptr);
            vkDestroyImageView(m_Device, image.view, nullptr);
        }
        vkDestroySwapchainKHR(m_Device, m_Handle, nullptr);
    }

    std::variant<std::unique_ptr<SwapchainGeneration>, RhiError>
    SwapchainGeneration::Create(VkDevice device, VkSurfaceKHR surface,
                                const SwapchainSupport& support, VkExtent2D clientExtent,
                                VkPresentModeKHR presentMode, bool usePresentFences,
                                const SwapchainGeneration* previous)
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
        info.presentMode = presentMode;
        // Keep obscured pixels defined: exposing the window does not trigger a redraw.
        info.clipped = VK_FALSE;
        info.oldSwapchain = previous ? previous->m_Handle : VK_NULL_HANDLE;

        auto swapchain =
            std::unique_ptr<SwapchainGeneration>(new SwapchainGeneration(device, extent));
        VkSwapchainKHR handle = VK_NULL_HANDLE;
        if (const auto result = vkCreateSwapchainKHR(device, &info, nullptr, &handle);
            result != VK_SUCCESS)
        {
            return RhiError{"vkCreateSwapchainKHR", "window surface", vulkan::Code(result)};
        }
        swapchain->m_Handle = handle;
        if (auto error = swapchain->CreateImages(support.format, usePresentFences))
        {
            return *error;
        }
        return swapchain;
    }

    std::optional<RhiError> SwapchainGeneration::CreateImages(VkFormat format,
                                                              bool usePresentFences)
    {
        uint32_t count = 0;
        auto result = vkGetSwapchainImagesKHR(m_Device, m_Handle, &count, nullptr);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkGetSwapchainImagesKHR", "window swapchain", vulkan::Code(result)};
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
            return RhiError{"vkGetSwapchainImagesKHR", "window swapchain", vulkan::Code(result)};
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
                return RhiError{"vkCreateImageView", "swapchain color attachment",
                                vulkan::Code(result)};
            }
            image.view = createdView;

            // The next acquire wait for this image orders reuse after the previous present.
            VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            VkSemaphore readyToPresent = VK_NULL_HANDLE;
            result = vkCreateSemaphore(m_Device, &semaphore, nullptr, &readyToPresent);
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkCreateSemaphore", "swapchain image present wait",
                                vulkan::Code(result)};
            }
            image.readyToPresent = readyToPresent;
            if (usePresentFences)
            {
                VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                VkFence presentFence = VK_NULL_HANDLE;
                result = vkCreateFence(m_Device, &fence, nullptr, &presentFence);
                if (result != VK_SUCCESS)
                {
                    return RhiError{"vkCreateFence", "swapchain image present completion",
                                    vulkan::Code(result)};
                }
                image.presentFence = presentFence;
            }
        }
        return {};
    }

    uint32_t SwapchainGeneration::GetImageCount() const
    {
        return static_cast<uint32_t>(m_Images.size());
    }

    const SwapchainGeneration::Image& SwapchainGeneration::GetImage(uint32_t imageIndex) const
    {
        return m_Images[imageIndex];
    }

    VkResult SwapchainGeneration::Acquire(uint64_t timeoutNs, VkSemaphore acquired, VkFence fence,
                                          uint32_t& imageIndex) const
    {
        return vkAcquireNextImageKHR(m_Device, m_Handle, timeoutNs, acquired, fence, &imageIndex);
    }

    VkResult SwapchainGeneration::PreparePresent(uint32_t imageIndex, uint64_t timeoutNs)
    {
        auto& image = m_Images[imageIndex];
        if (!image.presentFencePending)
        {
            return VK_SUCCESS;
        }
        auto result = vkWaitForFences(m_Device, 1, &image.presentFence, VK_TRUE, timeoutNs);
        if (result == VK_SUCCESS)
        {
            result = vkResetFences(m_Device, 1, &image.presentFence);
            image.presentFencePending = result != VK_SUCCESS;
        }
        return result;
    }

    bool IsPresentEnqueued(VkResult result)
    {
        // Even an out-of-date or lost surface has a queued present semaphore wait.
        return result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR ||
               result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR;
    }

    VkResult SwapchainGeneration::Present(VkQueue queue, uint32_t imageIndex)
    {
        auto& image = m_Images[imageIndex];
        VkSwapchainPresentFenceInfoEXT fence{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT};
        fence.swapchainCount = 1;
        fence.pFences = &image.presentFence;
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.pNext = image.presentFence ? &fence : nullptr;
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &image.readyToPresent;
        present.swapchainCount = 1;
        present.pSwapchains = &m_Handle;
        present.pImageIndices = &imageIndex;
        const auto result = vkQueuePresentKHR(queue, &present);
        if (IsPresentEnqueued(result))
        {
            image.wasPresented = result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
            m_HasQueuedPresent = true;
            image.presentFencePending = image.presentFence != VK_NULL_HANDLE;
        }
        return result;
    }

    VkResult SwapchainGeneration::WaitForPresents(uint64_t timeoutNs) const
    {
        for (const auto& image : m_Images)
        {
            if (image.presentFencePending)
            {
                const auto result =
                    vkWaitForFences(m_Device, 1, &image.presentFence, VK_TRUE, timeoutNs);
                if (result != VK_SUCCESS)
                {
                    return result;
                }
            }
        }
        return VK_SUCCESS;
    }
}
