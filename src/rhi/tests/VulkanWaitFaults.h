#pragma once

namespace origo::rhi::tests
{
    enum class VulkanWaitFault
    {
        RetiredPresentFence,
        ShutdownDeviceIdle
    };

    // A one-shot result override in the swapchain test executable's Vulkan entry points.
    void ArmVulkanWaitFault(VulkanWaitFault fault);
}
