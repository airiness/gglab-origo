#pragma once

#include "VulkanSwapchainGeneration.h"
#include "VulkanAdapters.h"

#include <span>
#include <string>
#include <variant>
#include <vector>

namespace origo::rhi::vulkan
{
    // How one adapter's graphics queue presents to one surface.
    struct PresentationSetup
    {
        uint32_t queueFamilyIndex;
        SwapchainSupport swapchain;
        // A swapchain_maintenance1 extension name when present fences are available.
        const char* presentFenceExtension = nullptr;
    };

    // Reports how old swapchain generations are released on this adapter.
    void AddSwapchainRetirementDetail(AdapterInfo& adapter, const char* presentFenceExtension);
    // The instance extensions for presenting through the platform's surface extension.
    [[nodiscard]] std::variant<std::vector<const char*>, RhiError>
    GetPresentationInstanceExtensions(const char* platformSurfaceExtension);
    [[nodiscard]] std::variant<SwapchainSupport, RhiError>
    ProbeSwapchain(VkPhysicalDevice gpu, VkSurfaceKHR surface, const std::string& name);
    // Missing capabilities go to `reasons` with a monostate result. A failed native query is an
    // error.
    [[nodiscard]] std::variant<PresentationSetup, std::monostate, RhiError>
    ProbePresentation(const PhysicalAdapter& gpu, VkSurfaceKHR surface,
                      std::span<const char* const> instanceExtensions,
                      std::vector<std::string>& reasons, bool requiresCompute = false);
}
