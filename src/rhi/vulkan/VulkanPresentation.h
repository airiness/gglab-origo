#pragma once

#include "VulkanInstance.h"

namespace origo::rhi::vulkan
{
    [[nodiscard]] std::optional<RhiError> EnableInstancePresentation(Instance& instance,
                                                                     VkInstanceCreateInfo& info);

    struct PresentationSetup
    {
        uint32_t queueFamilyIndex;
        const char* presentFenceExtension;
        SwapchainReplacement replacement;

        void AddDetails(AdapterInfo& adapter) const;
        // The feature chain borrows this setup until device creation finishes.
        void Enable(std::vector<const char*>& extensions, void*& features) &;

        VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
    };

    // Recheck the actual target for each enumeration and device creation.
    [[nodiscard]] std::variant<PresentationSetup, AdapterRejection, RhiError>
    ProbePresentation(const PhysicalAdapter& gpu, const detail::SurfaceBackend& target,
                      bool requiresCompute);
}
