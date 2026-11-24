#include "VulkanInstance.h"

#include "VulkanResults.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <vulkan/vulkan_win32.h>

#include <algorithm>
#include <cstdio>
#include <string_view>
#include <utility>

namespace origo::rhi
{
    const char* vulkan::GetPlatformSurfaceExtension()
    {
        return VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
    }

    vulkan::Surface::~Surface()
    {
        if (surface && owner.retainUntilExit)
        {
            std::fputs("Retained Vulkan surface until process exit\n", stderr);
        }
        else if (surface)
        {
            vkDestroySurfaceKHR(owner.instance.get(), surface, nullptr);
        }
    }

    std::variant<std::unique_ptr<detail::SurfaceBackend>, RhiError>
    vulkan::Instance::CreateSurface(Win32WindowHandle window)
    {
        const std::string_view platformExtension = vulkan::GetPlatformSurfaceExtension();
        const bool presents =
            std::ranges::any_of(extensions, [platformExtension](const char* extension)
                                { return extension == platformExtension; });
        if (!presents)
        {
            return RhiError{
                "surface creation", "the instance was created without presentation", {}};
        }
        VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        info.hwnd = static_cast<HWND>(window.hwnd);
        info.hinstance = static_cast<HINSTANCE>(window.hinstance);
        auto state = std::make_unique<vulkan::Surface>(*this);
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        const VkResult result = vkCreateWin32SurfaceKHR(instance.get(), &info, nullptr, &surface);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkCreateWin32SurfaceKHR", "native window", vulkan::Code(result)};
        }
        state->surface = surface;
        return state;
    }
}
