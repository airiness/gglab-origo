#pragma once

#include <origo/rhi/AdapterInfo.h>

#include <vulkan/vulkan.h>

#include <memory>
#include <optional>
#include <variant>
#include <vector>

namespace origo::rhi::vulkan
{
    struct DestroyInstance
    {
        void operator()(VkInstance instance) const { vkDestroyInstance(instance, nullptr); }
    };

    using UniqueInstance = std::unique_ptr<VkInstance_T, DestroyInstance>;

    struct PhysicalAdapter
    {
        VkPhysicalDevice handle;
        AdapterInfo info;
        // The first queue family with graphics support.
        std::optional<uint32_t> graphicsQueueFamilyIndex;
    };

    [[nodiscard]] ApiVersion UnpackVersion(uint32_t version);
    [[nodiscard]] std::variant<std::vector<PhysicalAdapter>, RhiError>
    EnumeratePhysicalAdapters(VkInstance instance);
    // Reports the queue family a device would use. `presents` marks a family that also presents.
    void AddQueueFamilyDetail(AdapterInfo& adapter, std::optional<uint32_t> queueFamilyIndex,
                              bool presents);
    [[nodiscard]] std::optional<uint32_t>
    FindMemoryType(const VkPhysicalDeviceMemoryProperties& memory, uint32_t allowedTypes,
                   VkMemoryPropertyFlags required);
}
