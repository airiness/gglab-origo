#pragma once

#include "VulkanDevice.h"

#if ORIGO_DEVELOPMENT_BUILD
#include <utility>

namespace origo::rhi
{
    struct DeviceAccess
    {
        static void SetFaultPlan(Device& device, vulkan::FaultPlan plan)
        {
            auto& state = *device.m_State;
            state.CheckThread();
            state.faults = std::move(plan);
        }
    };
}
#endif
