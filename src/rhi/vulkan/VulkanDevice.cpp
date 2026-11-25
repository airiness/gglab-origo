#include "VulkanDevice.h"

#include "VulkanResults.h"

#include <origo/core/DevAssert.h>

#include <vk_mem_alloc.h>

#include <cstdio>
#include <limits>

namespace origo::rhi::vulkan
{
    std::optional<RhiError> Device::InitializeAllocator(VkInstance instance)
    {
        VmaVulkanFunctions functions{};
        functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
        functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
        VmaAllocatorCreateInfo info{};
        info.instance = instance;
        info.physicalDevice = gpu;
        info.device = device;
        info.vulkanApiVersion = VK_API_VERSION_1_4;
        info.pVulkanFunctions = &functions;
        const auto result = vmaCreateAllocator(&info, &allocator);
        if (result != VK_SUCCESS)
        {
            return Error("vmaCreateAllocator", adapterName.c_str(), result);
        }
        return {};
    }

    Device::~Device()
    {
        if (device && retainNative)
        {
            std::fputs("Retained Vulkan device until process exit\n", stderr);
        }
        else if (device)
        {
            if (allocator)
            {
#if ORIGO_DEVELOPMENT_BUILD
                VmaTotalStatistics statistics{};
                vmaCalculateStatistics(allocator, &statistics);
                ORIGO_DEV_ASSERT(statistics.total.statistics.allocationCount == 0);
#endif
                vmaDestroyAllocator(allocator);
            }
            vkDestroySemaphore(device, graphics.timeline, nullptr);
            vkDestroyDevice(device, nullptr);
        }
    }

    uint32_t Device::MaxCopyRowPitch() const
    {
        return static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
    }
}
