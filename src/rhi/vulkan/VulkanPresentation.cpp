#include "VulkanPresentation.h"

#include "VulkanSurfaceSupport.h"

#include <utility>

namespace origo::rhi::vulkan
{
    std::optional<RhiError> EnableInstancePresentation(Instance& instance,
                                                       VkInstanceCreateInfo& info)
    {
        auto extensions = GetPresentationInstanceExtensions(GetPlatformSurfaceExtension());
        if (auto* error = std::get_if<RhiError>(&extensions))
        {
            return std::move(*error);
        }
        instance.extensions = std::get<std::vector<const char*>>(std::move(extensions));
        info.enabledExtensionCount = static_cast<uint32_t>(instance.extensions.size());
        info.ppEnabledExtensionNames = instance.extensions.data();
        return {};
    }

    void PresentationSetup::AddDetails(AdapterInfo& adapter) const
    {
        AddQueueFamilyDetail(adapter, queueFamilyIndex, true);
        adapter.backendDetails.push_back(
            {"swapchainRetirement", "Swapchain retirement",
             presentFenceExtension ? std::string(presentFenceExtension) + " present fences"
                                   : "base WSI (reacquire proof; device idle at shutdown)"});
    }

    void PresentationSetup::Enable(std::vector<const char*>& extensions, void*& features) &
    {
        extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        if (presentFenceExtension)
        {
            extensions.push_back(presentFenceExtension);
            maintenance.swapchainMaintenance1 = VK_TRUE;
            maintenance.pNext = features;
            features = &maintenance;
        }
    }
}
