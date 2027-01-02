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
        const bool serial = replacement == SwapchainReplacement::Serial;
        std::string retirement;
        if (presentFenceExtension)
        {
            retirement = std::string(presentFenceExtension) + " present fences";
        }
        else
        {
            retirement = serial ? "base WSI (serial rebuild blocked after queued present)"
                                : "base WSI (reacquire proof; device idle at shutdown)";
        }
        adapter.backendDetails.push_back(
            {"swapchainRetirement", "Swapchain retirement", std::move(retirement)});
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
