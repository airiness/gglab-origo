#pragma once

#include "VulkanSwapchainGeneration.h"

#include <string>
#include <variant>
#include <vector>

namespace origo::rhi::vulkan
{
    [[nodiscard]] std::variant<std::vector<const char*>, RhiError>
    GetPresentationInstanceExtensions(const char* platformSurfaceExtension);
    [[nodiscard]] std::variant<SwapchainSupport, RhiError>
    ProbeSwapchain(VkPhysicalDevice gpu, VkSurfaceKHR surface, const std::string& name);
}
