#include "VulkanWaitFaults.h"

#include <vulkan/vulkan.h>

#include <cstdio>
#include <cstdlib>
#include <optional>

namespace
{
    using origo::rhi::tests::VulkanWaitFault;
    thread_local std::optional<VulkanWaitFault> fault;
    constexpr uint64_t kFenceWaitTimeoutNs = 5'000'000'000;

    template <typename Function> Function ResolveDeviceCommand(VkDevice device, const char* name)
    {
        const auto command = reinterpret_cast<Function>(vkGetDeviceProcAddr(device, name));
        if (!command)
        {
            std::fprintf(stderr, "Vulkan wait fault test could not resolve %s\n", name);
            std::abort();
        }
        return command;
    }

    VkResult ReportFault(const char* operation, VkResult result)
    {
        std::fprintf(stderr, "Vulkan wait fault: %s completed; returning VkResult %d\n", operation,
                     static_cast<int>(result));
        return result;
    }
}

void origo::rhi::tests::ArmVulkanWaitFault(VulkanWaitFault requested)
{
    fault = requested;
}

// These replacements require a static RHI library that calls the Vulkan loader symbols directly.
// The test executable supplies the symbols and forwards each wait through real device dispatch.
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(VkDevice device, uint32_t fenceCount,
                                                          const VkFence* fences, VkBool32 waitAll,
                                                          uint64_t timeout)
{
    constexpr const char* operation = "vkWaitForFences";
    const auto wait = ResolveDeviceCommand<PFN_vkWaitForFences>(device, operation);
    const auto result = wait(device, fenceCount, fences, waitAll, timeout);
    if (fault != VulkanWaitFault::RetiredPresentFence || timeout != 0)
    {
        return result;
    }
    fault.reset();
    const auto completed = result == VK_TIMEOUT
                               ? wait(device, fenceCount, fences, waitAll, kFenceWaitTimeoutNs)
                               : result;
    return completed == VK_SUCCESS ? ReportFault(operation, VK_ERROR_OUT_OF_HOST_MEMORY)
                                   : completed;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice device)
{
    constexpr const char* operation = "vkDeviceWaitIdle";
    const auto wait = ResolveDeviceCommand<PFN_vkDeviceWaitIdle>(device, operation);
    const auto result = wait(device);
    if (fault != VulkanWaitFault::ShutdownDeviceIdle)
    {
        return result;
    }
    fault.reset();
    return result == VK_SUCCESS ? ReportFault(operation, VK_ERROR_DEVICE_LOST) : result;
}
