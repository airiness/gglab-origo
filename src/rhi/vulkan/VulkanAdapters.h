#pragma once

#include <origo/rhi/AdapterInfo.h>

#include <vulkan/vulkan.h>

#include <memory>
#include <span>

namespace origo::rhi::vulkan
{
    struct DestroyInstance
    {
        void operator()(VkInstance instance) const { vkDestroyInstance(instance, nullptr); }
    };

    using Instance = std::unique_ptr<VkInstance_T, DestroyInstance>;

    struct PhysicalAdapter
    {
        VkPhysicalDevice handle;
        AdapterInfo info;
    };

    struct AdapterInventory
    {
        Instance instance;
        ApiVersion loaderVersion;
        std::vector<PhysicalAdapter> adapters;
    };

    [[nodiscard]] std::variant<AdapterInventory, RhiError>
    EnumeratePhysicalAdapters(std::span<const char* const> extensions = {});
    [[nodiscard]] std::optional<uint32_t>
    FindMemoryType(const VkPhysicalDeviceMemoryProperties& memory, uint32_t allowedTypes,
                   VkMemoryPropertyFlags required);
}
