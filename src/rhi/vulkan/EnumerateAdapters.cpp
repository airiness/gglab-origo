#include "VulkanAdapters.h"

#include <algorithm>
#include <format>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        ApiVersion UnpackVersion(uint32_t version)
        {
            return {VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version),
                    VK_API_VERSION_PATCH(version)};
        }

        AdapterInfo DescribeAdapter(VkPhysicalDevice device)
        {
            VkPhysicalDeviceIDProperties identity{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            properties.pNext = &identity;
            vkGetPhysicalDeviceProperties2(device, &properties);

            AdapterInfo adapter{};
            adapter.name = properties.properties.deviceName;
            static_assert(sizeof(identity.deviceUUID) == sizeof(adapter.deviceUuid));
            std::copy_n(identity.deviceUUID, adapter.deviceUuid.size(), adapter.deviceUuid.begin());
            adapter.apiVersion = UnpackVersion(properties.properties.apiVersion);
            adapter.driverVersion = properties.properties.driverVersion;
            if (properties.properties.apiVersion >= VK_API_VERSION_1_2)
            {
                VkPhysicalDeviceDriverProperties driver{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
                properties.pNext = &driver;
                vkGetPhysicalDeviceProperties2(device, &properties);
                const auto& version = driver.conformanceVersion;
                adapter.driver = DriverInfo{driver.driverName, driver.driverInfo,
                                            static_cast<uint32_t>(driver.driverID),
                                            std::format("{}.{}.{}.{}", version.major, version.minor,
                                                        version.subminor, version.patch)};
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
                    adapter.graphicsQueueFamilyIndex = index;
                    break;
                }
            }
            return adapter;
        }
    }

    std::variant<vulkan::AdapterInventory, RhiError>
    vulkan::EnumeratePhysicalAdapters(std::span<const char* const> extensions)
    {
        uint32_t version = VK_API_VERSION_1_0;
        auto enumerateVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
            vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
        if (enumerateVersion)
        {
            const VkResult result = enumerateVersion(&version);
            if (result != VK_SUCCESS)
            {
                return AdapterEnumerationError{"vkEnumerateInstanceVersion", "Loader query failed",
                                               result};
            }
        }
        const ApiVersion loaderVersion = UnpackVersion(version);
        if (version < VK_API_VERSION_1_4)
        {
            return AdapterEnumerationError{"loader version",
                                           std::format("Vulkan 1.4 required, found {}.{}.{}",
                                                       loaderVersion.major, loaderVersion.minor,
                                                       loaderVersion.patch),
                                           std::nullopt};
        }

        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "Origo";
        app.apiVersion = VK_API_VERSION_1_4;
        VkInstanceCreateInfo createInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        createInfo.pApplicationInfo = &app;
        createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        createInfo.ppEnabledExtensionNames = extensions.data();
        VkInstance instance = VK_NULL_HANDLE;
        VkResult result = vkCreateInstance(&createInfo, nullptr, &instance);
        if (result != VK_SUCCESS)
        {
            return AdapterEnumerationError{"vkCreateInstance",
                                           extensions.empty() ? "Headless instance creation failed"
                                                              : "Window instance creation failed",
                                           result};
        }
        AdapterInventory inventory{Instance(instance), loaderVersion, {}};

        // The set of physical devices may change between the count and fill calls.
        constexpr unsigned kMaxEnumerationAttempts = 4;
        for (unsigned attempt = 0; attempt < kMaxEnumerationAttempts; ++attempt)
        {
            uint32_t count = 0;
            result = vkEnumeratePhysicalDevices(instance, &count, nullptr);
            if (result != VK_SUCCESS)
            {
                return AdapterEnumerationError{"vkEnumeratePhysicalDevices",
                                               "Device count query failed", result};
            }
            if (count == 0)
            {
                return inventory;
            }
            std::vector<VkPhysicalDevice> devices(count);
            result = vkEnumeratePhysicalDevices(instance, &count, devices.data());
            if (result == VK_INCOMPLETE)
            {
                continue;
            }
            if (result != VK_SUCCESS)
            {
                return AdapterEnumerationError{"vkEnumeratePhysicalDevices",
                                               "Device enumeration failed", result};
            }
            inventory.adapters.reserve(count);
            for (uint32_t index = 0; index < count; ++index)
            {
                inventory.adapters.push_back({devices[index], DescribeAdapter(devices[index])});
            }
            return inventory;
        }
        return AdapterEnumerationError{"vkEnumeratePhysicalDevices", "Device list kept changing",
                                       VK_INCOMPLETE};
    }

    std::variant<AdapterList, RhiError> EnumerateAdapters()
    {
        auto result = vulkan::EnumeratePhysicalAdapters();
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return std::move(*error);
        }
        auto& inventory = std::get<vulkan::AdapterInventory>(result);
        AdapterList list{inventory.loaderVersion, {}};
        list.adapters.reserve(inventory.adapters.size());
        for (auto& adapter : inventory.adapters)
        {
            list.adapters.push_back(std::move(adapter.info));
        }
        return list;
    }
}
