#include "VulkanInstance.h"

#include <algorithm>
#include <cstdio>
#include <string_view>
#include <utility>

namespace origo::rhi
{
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
    vulkan::Instance::CreateSurface(const detail::WindowBorrow& window)
    {
        const std::string_view platformExtension = vulkan::GetPlatformSurfaceExtension();
        const bool presents =
            std::ranges::any_of(extensions, [platformExtension](const char* extension)
                                { return extension == platformExtension; });
        if (!presents)
        {
            return detail::UsageError("surface creation",
                                      "the instance was created without presentation");
        }
        auto state = std::make_unique<vulkan::Surface>(*this);
        auto result = CreatePlatformSurface(instance.get(), window);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        state->surface = std::get<VkSurfaceKHR>(result);
        return state;
    }
}
