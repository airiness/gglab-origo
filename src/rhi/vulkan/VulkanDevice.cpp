#include "VulkanDevice.h"

#include <cstdio>
#include <limits>

namespace origo::rhi::vulkan
{
    Device::~Device()
    {
        if (device && retainNative)
        {
            std::fputs("Retained Vulkan device until process exit\n", stderr);
        }
        else if (device)
        {
            vkDestroySemaphore(device, graphics.timeline, nullptr);
            vkDestroyDevice(device, nullptr);
        }
    }

    uint32_t Device::MaxCopyRowPitch() const
    {
        return static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
    }
}
