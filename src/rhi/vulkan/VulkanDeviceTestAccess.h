#pragma once

#include "../RhiImpl.h"
#include "VulkanDevice.h"

#if ORIGO_DEVELOPMENT_BUILD
#include <utility>

namespace origo::rhi
{
    struct DeviceAccess
    {
        static void SetFaultPlan(Device& device, vulkan::FaultPlan plan)
        {
            auto& impl = *device.m_Impl;
            impl.CheckThread();
            static_cast<vulkan::Device&>(*impl.backend).faults = std::move(plan);
        }
    };
}
#endif
