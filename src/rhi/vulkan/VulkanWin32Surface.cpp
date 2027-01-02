#include "VulkanInstance.h"
#include "VulkanResults.h"
#include "win32/WindowBorrow.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <vulkan/vulkan_win32.h>

namespace origo::rhi::vulkan
{
    SwapchainReplacement GetPlatformSwapchainReplacement()
    {
        return SwapchainReplacement::Overlap;
    }

    const char* GetPlatformSurfaceExtension()
    {
        return VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
    }

    std::variant<VkSurfaceKHR, RhiError> CreatePlatformSurface(VkInstance instance,
                                                               const detail::WindowBorrow& window)
    {
        VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        info.hwnd = static_cast<HWND>(window.hwnd);
        info.hinstance = static_cast<HINSTANCE>(window.hinstance);
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        const VkResult result = vkCreateWin32SurfaceKHR(instance, &info, nullptr, &surface);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkCreateWin32SurfaceKHR", "native window", Code(result)};
        }
        return surface;
    }
}
