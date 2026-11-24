#include "VulkanAdapters.h"

#include "VulkanResults.h"

#include <algorithm>
#include <format>
#include <string>

namespace origo::rhi
{
    namespace
    {
        vulkan::PhysicalAdapter DescribeAdapter(VkPhysicalDevice device)
        {
            VkPhysicalDeviceIDProperties identity{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            properties.pNext = &identity;
            vkGetPhysicalDeviceProperties2(device, &properties);

            vulkan::PhysicalAdapter gpu{device, {}, properties.properties.apiVersion, {}};
            AdapterInfo& adapter = gpu.info;
            adapter.name = properties.properties.deviceName;
            AdapterUuid uuid{};
            static_assert(sizeof(identity.deviceUUID) == sizeof(uuid));
            std::copy_n(identity.deviceUUID, uuid.size(), uuid.begin());
            adapter.deviceUuid = uuid;
            if (identity.deviceLUIDValid)
            {
                AdapterLuid luid{};
                static_assert(sizeof(identity.deviceLUID) == sizeof(luid));
                std::copy_n(identity.deviceLUID, luid.size(), luid.begin());
                adapter.deviceLuid = luid;
            }
            adapter.backendDetails.push_back(
                {"apiVersion", "Vulkan API", vulkan::FormatVersion(gpu.apiVersion)});
            adapter.backendDetails.push_back({"driverVersionRaw", "Driver version (raw)",
                                              std::to_string(properties.properties.driverVersion)});
            if (properties.properties.apiVersion >= VK_API_VERSION_1_2)
            {
                VkPhysicalDeviceDriverProperties driver{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
                properties.pNext = &driver;
                vkGetPhysicalDeviceProperties2(device, &properties);
                adapter.driver = DriverInfo{driver.driverName, driver.driverInfo};
                const auto& version = driver.conformanceVersion;
                adapter.backendDetails.push_back(
                    {"driverId", "Driver ID", std::to_string(static_cast<int>(driver.driverID))});
                adapter.backendDetails.push_back(
                    {"conformanceVersion", "Conformance version",
                     std::format("{}.{}.{}.{}", version.major, version.minor, version.subminor,
                                 version.patch)});
            }
            if (properties.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
            {
                adapter.kind = AdapterKind::Discrete;
            }
            else if (properties.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
            {
                adapter.kind = AdapterKind::Integrated;
            }

            uint32_t count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families.data());
            for (uint32_t index = 0; index < count; ++index)
            {
                if (families[index].queueCount > 0 &&
                    (families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                {
                    gpu.graphicsQueueFamilyIndex = index;
                    break;
                }
            }
            return gpu;
        }
    }

    std::string vulkan::FormatVersion(uint32_t version)
    {
        return std::format("{}.{}.{}", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version),
                           VK_API_VERSION_PATCH(version));
    }

    std::variant<std::vector<vulkan::PhysicalAdapter>, RhiError>
    vulkan::EnumeratePhysicalAdapters(VkInstance instance)
    {
        // The set of physical devices may change between the count and fill calls.
        constexpr unsigned kMaxEnumerationAttempts = 4;
        for (unsigned attempt = 0; attempt < kMaxEnumerationAttempts; ++attempt)
        {
            uint32_t count = 0;
            VkResult result = vkEnumeratePhysicalDevices(instance, &count, nullptr);
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkEnumeratePhysicalDevices", "Device count query failed",
                                vulkan::Code(result)};
            }
            std::vector<PhysicalAdapter> adapters;
            if (count == 0)
            {
                return adapters;
            }
            std::vector<VkPhysicalDevice> devices(count);
            result = vkEnumeratePhysicalDevices(instance, &count, devices.data());
            if (result == VK_INCOMPLETE)
            {
                continue;
            }
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkEnumeratePhysicalDevices", "Device enumeration failed",
                                vulkan::Code(result)};
            }
            adapters.reserve(count);
            for (uint32_t index = 0; index < count; ++index)
            {
                adapters.push_back(DescribeAdapter(devices[index]));
            }
            return adapters;
        }
        return RhiError{"vkEnumeratePhysicalDevices", "Device list kept changing",
                        vulkan::Code(VK_INCOMPLETE)};
    }

    void vulkan::AddQueueFamilyDetail(AdapterInfo& adapter,
                                      std::optional<uint32_t> queueFamilyIndex, bool presents)
    {
        adapter.backendDetails.push_back(
            {presents ? "graphicsPresentQueueFamily" : "graphicsQueueFamily",
             presents ? "Graphics/present queue family" : "Graphics queue family",
             queueFamilyIndex ? std::to_string(*queueFamilyIndex) : "none"});
    }
}
