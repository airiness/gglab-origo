#include "VulkanInstance.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <vulkan/vulkan_win32.h>

#include <algorithm>
#include <string_view>
#include <utility>

namespace origo::rhi
{
    const char* vulkan::GetPlatformSurfaceExtension()
    {
        return VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
    }

    Surface::State::~State()
    {
        ORIGO_DEV_ASSERT(instance->ownerThread == std::this_thread::get_id());
        ORIGO_DEV_ASSERT(borrowers.live == 0);
        if (surface && !instance->retainUntilExit)
        {
            vkDestroySurfaceKHR(instance->instance.get(), surface, nullptr);
        }
    }

    Surface::Surface(std::unique_ptr<State> state) : m_State(std::move(state))
    {
    }
    Surface::Surface(Surface&&) noexcept = default;
    Surface::~Surface() = default;

    std::variant<Surface, RhiError> Surface::Create(Instance& instance, Win32WindowHandle window)
    {
        auto& owner = *instance.m_State;
        ORIGO_DEV_ASSERT(owner.ownerThread == std::this_thread::get_id());
        const std::string_view platformExtension = vulkan::GetPlatformSurfaceExtension();
        const bool presents =
            std::ranges::any_of(owner.extensions, [platformExtension](const char* extension)
                                { return extension == platformExtension; });
        if (!presents)
        {
            return RhiError{
                "surface creation", "the instance was created without presentation", {}};
        }
        VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        info.hwnd = static_cast<HWND>(window.hwnd);
        info.hinstance = static_cast<HINSTANCE>(window.hinstance);
        auto state = std::make_unique<State>(owner);
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        const VkResult result =
            vkCreateWin32SurfaceKHR(owner.instance.get(), &info, nullptr, &surface);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkCreateWin32SurfaceKHR", "native window", result};
        }
        state->surface = surface;
        return Surface(std::move(state));
    }
}
