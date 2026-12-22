#include "VulkanPresentProbe.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <bit>
#include <cstdio>

namespace
{
    thread_local bool observing = false;
}

void origo::rhi::tests::ObserveVulkanPresentation()
{
    observing = true;
}

// The hidden-window test links the static RHI. Forward its instance-level WSI query through
// the same loader and report only a complete list, not a count or VK_INCOMPLETE result.
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfacePresentModesKHR(
    VkPhysicalDevice gpu, VkSurfaceKHR surface, uint32_t* count, VkPresentModeKHR* modes)
{
    static const auto query =
        std::bit_cast<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(GetProcAddress(
            GetModuleHandleW(L"vulkan-1.dll"), "vkGetPhysicalDeviceSurfacePresentModesKHR"));
    if (!query)
    {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    const auto result = query(gpu, surface, count, modes);
    if (observing && result == VK_SUCCESS && modes)
    {
        const auto end = modes + *count;
        const bool supported = std::find(modes, end, VK_PRESENT_MODE_IMMEDIATE_KHR) != end;
        std::fprintf(stderr, "Vulkan surface IMMEDIATE: %s\n", supported ? "yes" : "no");
    }
    return result;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL
vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                     const VkAllocationCallbacks* allocator, VkSwapchainKHR* swapchain)
{
    if (observing)
    {
        std::fprintf(stderr, "Vulkan swapchain create: %s\n",
                     info->presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "IMMEDIATE" : "other");
    }
    const auto create = reinterpret_cast<PFN_vkCreateSwapchainKHR>(
        vkGetDeviceProcAddr(device, "vkCreateSwapchainKHR"));
    return create ? create(device, info, allocator, swapchain) : VK_ERROR_INITIALIZATION_FAILED;
}
