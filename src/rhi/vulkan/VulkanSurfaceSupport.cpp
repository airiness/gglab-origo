#include "VulkanSurfaceSupport.h"

#include "VulkanResults.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace origo::rhi
{
    namespace
    {
        constexpr VkFormat kSurfaceFormats[] = {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB,
                                                VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};

        template <typename Value, typename Query>
        std::variant<std::vector<Value>, RhiError> QueryList(Query query, const char* operation,
                                                             const std::string& context)
        {
            constexpr int kMaxAttempts = 4;
            for (int attempt = 0; attempt < kMaxAttempts; ++attempt)
            {
                uint32_t count = 0;
                VkResult result = query(&count, nullptr);
                if (result != VK_SUCCESS)
                {
                    return vulkan::Error(operation, context.c_str(), result);
                }
                std::vector<Value> values(count);
                if (count == 0)
                {
                    return values;
                }
                result = query(&count, values.data());
                if (result == VK_SUCCESS)
                {
                    values.resize(count);
                    return values;
                }
                if (result != VK_INCOMPLETE)
                {
                    return vulkan::Error(operation, context.c_str(), result);
                }
            }
            return RhiError{operation, context + ": list kept changing",
                            vulkan::Code(VK_INCOMPLETE)};
        }

        bool HasExtension(std::span<const VkExtensionProperties> extensions, std::string_view name)
        {
            return std::ranges::any_of(extensions, [name](const auto& extension)
                                       { return extension.extensionName == name; });
        }

        const char*
        GetPresentFenceExtension(VkPhysicalDevice gpu,
                                 std::span<const VkExtensionProperties> deviceExtensions,
                                 std::span<const char* const> instanceExtensions)
        {
            const auto hasInstance = [&](std::string_view name)
            {
                return std::ranges::any_of(instanceExtensions, [name](const char* extension)
                                           { return extension == name; });
            };
            const char* extension = nullptr;
            if (hasInstance(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME) &&
                HasExtension(deviceExtensions, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
            {
                extension = VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
            }
#if defined(VK_KHR_swapchain_maintenance1) && defined(VK_KHR_surface_maintenance1)
            if (hasInstance(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME) &&
                HasExtension(deviceExtensions, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
            {
                extension = VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
            }
#endif
            if (extension)
            {
                VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
                VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
                features.pNext = &maintenance;
                vkGetPhysicalDeviceFeatures2(gpu, &features);
                if (maintenance.swapchainMaintenance1)
                {
                    return extension;
                }
            }
            return nullptr;
        }
    }

    void vulkan::AddSwapchainRetirementDetail(AdapterInfo& adapter,
                                              const char* presentFenceExtension)
    {
        adapter.backendDetails.push_back(
            {"swapchainRetirement", "Swapchain retirement",
             presentFenceExtension ? std::string(presentFenceExtension) + " present fences"
                                   : "base WSI (reacquire proof; device idle at shutdown)"});
    }

    std::variant<std::vector<const char*>, RhiError>
    vulkan::GetPresentationInstanceExtensions(const char* platformSurfaceExtension)
    {
        auto queried = QueryList<VkExtensionProperties>(
            [](uint32_t* count, VkExtensionProperties* entries)
            { return vkEnumerateInstanceExtensionProperties(nullptr, count, entries); },
            "vkEnumerateInstanceExtensionProperties", "presentation");
        if (auto* error = std::get_if<RhiError>(&queried))
        {
            return std::move(*error);
        }
        const auto& available = std::get<std::vector<VkExtensionProperties>>(queried);
        std::vector<const char*> names{VK_KHR_SURFACE_EXTENSION_NAME, platformSurfaceExtension};
        std::string missing;
        for (const char* name : names)
        {
            if (!HasExtension(available, name))
            {
                missing += ' ';
                missing += name;
            }
        }
        if (!missing.empty())
        {
            return RhiError{
                "instance creation", "missing required presentation extensions:" + missing, {}};
        }
        if (HasExtension(available, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME))
        {
            if (HasExtension(available, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME))
            {
                names.push_back(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
            }
#if defined(VK_KHR_swapchain_maintenance1) && defined(VK_KHR_surface_maintenance1)
            if (HasExtension(available, VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME))
            {
                names.push_back(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
            }
#endif
            if (names.size() > 2)
            {
                names.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
            }
        }
        return names;
    }

    std::variant<vulkan::SwapchainSupport, RhiError>
    vulkan::ProbeSwapchain(VkPhysicalDevice gpu, VkSurfaceKHR surface, const std::string& name)
    {
        VkSurfaceCapabilitiesKHR caps{};
        const VkResult result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps);
        if (result != VK_SUCCESS)
        {
            return vulkan::Error("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", name.c_str(), result);
        }
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
        {
            return RhiError{
                "swapchain support", "swapchain images cannot be used as color attachments", {}};
        }
        auto formats = QueryList<VkSurfaceFormatKHR>(
            [&](uint32_t* count, VkSurfaceFormatKHR* entries)
            { return vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, count, entries); },
            "vkGetPhysicalDeviceSurfaceFormatsKHR", name);
        if (auto* error = std::get_if<RhiError>(&formats))
        {
            return std::move(*error);
        }
        const auto& available = std::get<std::vector<VkSurfaceFormatKHR>>(formats);
        const auto preferred = std::ranges::find_if(
            kSurfaceFormats,
            [&](VkFormat format)
            {
                return std::ranges::any_of(available,
                                           [format](const VkSurfaceFormatKHR& candidate)
                                           {
                                               return candidate.format == format &&
                                                      candidate.colorSpace ==
                                                          VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
                                           });
            });
        if (preferred == std::end(kSurfaceFormats))
        {
            return RhiError{"swapchain support",
                            "no RGBA8 or BGRA8 surface format in the sRGB nonlinear color space",
                            {}};
        }
        const auto modes = QueryList<VkPresentModeKHR>(
            [&](uint32_t* count, VkPresentModeKHR* entries)
            { return vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface, count, entries); },
            "vkGetPhysicalDeviceSurfacePresentModesKHR", name);
        if (const auto* error = std::get_if<RhiError>(&modes))
        {
            return *error;
        }
        const auto& presentModes = std::get<std::vector<VkPresentModeKHR>>(modes);
        const auto supports = [&](VkPresentModeKHR mode)
        { return std::ranges::find(presentModes, mode) != presentModes.end(); };
        return SwapchainSupport{caps, *preferred, supports(VK_PRESENT_MODE_MAILBOX_KHR),
                                supports(VK_PRESENT_MODE_IMMEDIATE_KHR)};
    }

    std::variant<vulkan::PresentationSetup, std::monostate, RhiError>
    vulkan::ProbePresentation(const PhysicalAdapter& gpu, VkSurfaceKHR surface,
                              std::span<const char* const> instanceExtensions,
                              std::vector<std::string>& reasons, bool requiresCompute)
    {
        const auto& name = gpu.info.name;
        const auto extensions = QueryList<VkExtensionProperties>(
            [&](uint32_t* count, VkExtensionProperties* entries)
            { return vkEnumerateDeviceExtensionProperties(gpu.handle, nullptr, count, entries); },
            "vkEnumerateDeviceExtensionProperties", name);
        if (const auto* error = std::get_if<RhiError>(&extensions))
        {
            return *error;
        }
        const auto& available = std::get<std::vector<VkExtensionProperties>>(extensions);
        if (!HasExtension(available, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
        {
            reasons.emplace_back("VK_KHR_swapchain unavailable");
            return std::monostate{};
        }

        uint32_t count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu.handle, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu.handle, &count, families.data());
        std::optional<uint32_t> graphicsPresentFamily;
        const VkQueueFlags required =
            requiresCompute ? VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT : VK_QUEUE_GRAPHICS_BIT;
        for (uint32_t index = 0; index < count; ++index)
        {
            if (!families[index].queueCount || (families[index].queueFlags & required) != required)
            {
                continue;
            }
            VkBool32 present = VK_FALSE;
            const VkResult result =
                vkGetPhysicalDeviceSurfaceSupportKHR(gpu.handle, index, surface, &present);
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkGetPhysicalDeviceSurfaceSupportKHR", name, vulkan::Code(result)};
            }
            if (present)
            {
                graphicsPresentFamily = index;
                break;
            }
        }
        if (!graphicsPresentFamily)
        {
            reasons.emplace_back(
                requiresCompute
                    ? "no queue family supports graphics, compute and presentation to this window"
                    : "no queue family supports both graphics and presentation to this window");
            return std::monostate{};
        }

        auto swapchain = ProbeSwapchain(gpu.handle, surface, name);
        if (auto* error = std::get_if<RhiError>(&swapchain))
        {
            if (error->backendCode)
            {
                return std::move(*error);
            }
            reasons.push_back(std::move(error->message));
            return std::monostate{};
        }
        return PresentationSetup{
            *graphicsPresentFamily, std::get<SwapchainSupport>(swapchain),
            GetPresentFenceExtension(gpu.handle, available, instanceExtensions)};
    }
}
