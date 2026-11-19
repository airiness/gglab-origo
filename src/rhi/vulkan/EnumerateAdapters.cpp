#include <origo/rhi/AdapterInfo.h>

#include <vulkan/vulkan.h>

#include <algorithm>
#include <format>
#include <memory>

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

    std::variant<AdapterList, AdapterEnumerationError> EnumerateAdapters()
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
        VkInstance instance = VK_NULL_HANDLE;
        VkResult result = vkCreateInstance(&createInfo, nullptr, &instance);
        if (result != VK_SUCCESS)
        {
            return AdapterEnumerationError{"vkCreateInstance", "Headless instance creation failed",
                                           result};
        }
        const auto destroy = [](VkInstance handle) { vkDestroyInstance(handle, nullptr); };
        const std::unique_ptr<VkInstance_T, decltype(destroy)> owner(instance, destroy);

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
            AdapterList list{loaderVersion, {}};
            if (count == 0)
            {
                return list;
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
            list.adapters.reserve(count);
            for (uint32_t index = 0; index < count; ++index)
            {
                list.adapters.push_back(DescribeAdapter(devices[index]));
            }
            return list;
        }
        return AdapterEnumerationError{"vkEnumeratePhysicalDevices", "Device list kept changing",
                                       VK_INCOMPLETE};
    }
}
