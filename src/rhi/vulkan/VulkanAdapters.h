#pragma once

#include <origo/rhi/AdapterInfo.h>

#include <vulkan/vulkan.h>

#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace origo::rhi::vulkan
{
    [[nodiscard]] inline BackendCode Code(VkResult result)
    {
        const auto value = static_cast<int32_t>(result);
        return {"VkResult", value, "VkResult " + std::to_string(value)};
    }

    struct DestroyInstance
    {
        void operator()(VkInstance instance) const { vkDestroyInstance(instance, nullptr); }
    };

    using UniqueInstance = std::unique_ptr<VkInstance_T, DestroyInstance>;

    struct PhysicalAdapter
    {
        VkPhysicalDevice handle;
        AdapterInfo info;
        // The packed version from VkPhysicalDeviceProperties.
        uint32_t apiVersion = 0;
        // The first queue family with graphics support.
        std::optional<uint32_t> graphicsQueueFamilyIndex;
    };

    // "major.minor.patch" of a packed Vulkan version.
    [[nodiscard]] std::string FormatVersion(uint32_t version);
    [[nodiscard]] std::variant<std::vector<PhysicalAdapter>, RhiError>
    EnumeratePhysicalAdapters(VkInstance instance);
    // Reports the queue family a device would use. `presents` marks a family that also presents.
    void AddQueueFamilyDetail(AdapterInfo& adapter, std::optional<uint32_t> queueFamilyIndex,
                              bool presents);
    [[nodiscard]] std::optional<uint32_t>
    FindMemoryType(const VkPhysicalDeviceMemoryProperties& memory, uint32_t allowedTypes,
                   VkMemoryPropertyFlags required);
}
