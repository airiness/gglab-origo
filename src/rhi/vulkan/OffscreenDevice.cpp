#include <origo/rhi/OffscreenDevice.h>

#include "VulkanAdapters.h"
#include "OffscreenTarget.h"

#include <origo/core/DevAssert.h>

#include <algorithm>
#include <cstdio>
#if ORIGO_DEVELOPMENT_BUILD
#include <thread>
#endif
#include <tuple>
#include <utility>

namespace origo::rhi
{
    std::optional<uint32_t> vulkan::FindMemoryType(const VkPhysicalDeviceMemoryProperties& memory,
                                                   uint32_t allowedTypes,
                                                   VkMemoryPropertyFlags required)
    {
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        {
            if ((allowedTypes & (1u << i)) &&
                (memory.memoryTypes[i].propertyFlags & required) == required)
            {
                return i;
            }
        }
        return {};
    }

    namespace
    {
        bool HasHostVisibleMemory(VkPhysicalDevice gpu, uint32_t allowedTypes)
        {
            VkPhysicalDeviceMemoryProperties memory{};
            vkGetPhysicalDeviceMemoryProperties(gpu, &memory);
            return vulkan::FindMemoryType(memory, allowedTypes, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
                .has_value();
        }

        std::optional<RhiError> CheckCapabilities(const vulkan::PhysicalAdapter& gpu,
                                                  std::vector<std::string>& reasons)
        {
            if (!gpu.info.graphicsQueueFamilyIndex)
            {
                reasons.emplace_back("no graphics queue family");
            }
            const auto version = gpu.info.apiVersion;
            if (version.major < 1 || (version.major == 1 && version.minor < 4))
            {
                reasons.emplace_back("Vulkan 1.4 required");
                return {};
            }

            VkPhysicalDeviceVulkan12Features features12{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            VkPhysicalDeviceVulkan13Features features13{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            features.pNext = &features12;
            features12.pNext = &features13;
            vkGetPhysicalDeviceFeatures2(gpu.handle, &features);
            if (!features12.timelineSemaphore)
            {
                reasons.emplace_back("timelineSemaphore unavailable");
            }
            if (!features13.synchronization2)
            {
                reasons.emplace_back("synchronization2 unavailable");
            }
            if (!features13.dynamicRendering)
            {
                reasons.emplace_back("dynamicRendering unavailable");
            }

            VkImageFormatProperties image{};
            const VkResult result = vkGetPhysicalDeviceImageFormatProperties(
                gpu.handle, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &image);
            if (result != VK_SUCCESS && result != VK_ERROR_FORMAT_NOT_SUPPORTED)
            {
                return RhiError{"vkGetPhysicalDeviceImageFormatProperties", gpu.info.name, result};
            }
            if (result == VK_ERROR_FORMAT_NOT_SUPPORTED ||
                !(image.sampleCounts & VK_SAMPLE_COUNT_1_BIT) ||
                image.maxExtent.width < OffscreenReadback::kWidth ||
                image.maxExtent.height < OffscreenReadback::kHeight)
            {
                reasons.emplace_back(
                    "7x5 single-sample RGBA8_UNORM color attachment / transfer source unavailable");
            }
            if (!HasHostVisibleMemory(gpu.handle, UINT32_MAX))
            {
                reasons.emplace_back("no host-visible memory type");
            }
            return {};
        }

        std::variant<VkDevice, RhiError> CreateLogicalDevice(const vulkan::PhysicalAdapter& gpu)
        {
            const float priority = 1.0f;
            VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            queue.queueFamilyIndex = *gpu.info.graphicsQueueFamilyIndex;
            queue.queueCount = 1;
            queue.pQueuePriorities = &priority;

            VkPhysicalDeviceVulkan13Features enabled13{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            enabled13.synchronization2 = VK_TRUE;
            enabled13.dynamicRendering = VK_TRUE;
            VkPhysicalDeviceVulkan12Features enabled12{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            enabled12.timelineSemaphore = VK_TRUE;
            enabled12.pNext = &enabled13;
            VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            info.pNext = &enabled12;
            info.queueCreateInfoCount = 1;
            info.pQueueCreateInfos = &queue;
            VkDevice device = VK_NULL_HANDLE;
            const VkResult result = vkCreateDevice(gpu.handle, &info, nullptr, &device);
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkCreateDevice", gpu.info.name, result};
            }
            return device;
        }

        std::variant<bool, RhiError> CheckReadbackMemory(const vulkan::PhysicalAdapter& gpu,
                                                         VkDevice device)
        {
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = sizeof(OffscreenReadback::pixels);
            info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            VkBuffer buffer = VK_NULL_HANDLE;
            const VkResult result = vkCreateBuffer(device, &info, nullptr, &buffer);
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkCreateBuffer", gpu.info.name + ": readback buffer probe failed",
                                result};
            }
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(device, buffer, &requirements);
            vkDestroyBuffer(device, buffer, nullptr);
            return HasHostVisibleMemory(gpu.handle, requirements.memoryTypeBits);
        }
    }

    struct OffscreenDevice::State
    {
        vulkan::Instance instance;
        VkPhysicalDevice gpu = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkQueue graphicsQueue = VK_NULL_HANDLE;
        std::unique_ptr<vulkan::OffscreenTarget> target;
        AdapterInfo adapter;
#if ORIGO_DEVELOPMENT_BUILD
        std::thread::id ownerThread = std::this_thread::get_id();
#endif
        ~State()
        {
            ORIGO_DEV_ASSERT(ownerThread == std::this_thread::get_id());
            if (target)
            {
                const VkResult drained = target->DrainPendingWork();
                if (drained != VK_SUCCESS && drained != VK_ERROR_DEVICE_LOST)
                {
                    // A failed final drain leaves these Vulkan objects in use until process exit.
                    std::fprintf(stderr,
                                 "offscreen teardown: completion unconfirmed (VkResult %d)\n",
                                 static_cast<int>(drained));
                    target.release();
                    instance.release();
                    return;
                }
                target.reset();
            }
            if (device)
            {
                vkDestroyDevice(device, nullptr);
            }
        }
    };

    OffscreenDevice::OffscreenDevice(std::unique_ptr<State> state) : m_State(std::move(state))
    {
    }
    OffscreenDevice::OffscreenDevice(OffscreenDevice&&) noexcept = default;
    OffscreenDevice::~OffscreenDevice() = default;

    const AdapterInfo& OffscreenDevice::GetAdapterInfo() const
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        return m_State->adapter;
    }

    std::variant<OffscreenReadback, RhiError>
    OffscreenDevice::ClearAndReadBack(const std::array<float, 4>& clearColor)
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        if (!m_State->target)
        {
            auto target = std::make_unique<vulkan::OffscreenTarget>(m_State->device);
            if (auto error =
                    target->Initialize(m_State->gpu, *m_State->adapter.graphicsQueueFamilyIndex))
            {
                return std::move(*error);
            }
            m_State->target = std::move(target);
        }
        return m_State->target->ClearAndReadBack(m_State->graphicsQueue, clearColor);
    }

    OffscreenDeviceResult OffscreenDevice::Create(std::optional<AdapterUuid> requested)
    {
        auto enumeration = vulkan::EnumeratePhysicalAdapters();
        if (auto* error = std::get_if<RhiError>(&enumeration))
        {
            return {{}, std::move(*error)};
        }
        auto& inventory = std::get<vulkan::AdapterInventory>(enumeration);
        std::ranges::sort(inventory.adapters, {}, [](const vulkan::PhysicalAdapter& gpu)
                          { return std::tie(gpu.info.kind, gpu.info.deviceUuid); });

        std::vector<OffscreenCandidate> candidates;
        candidates.reserve(inventory.adapters.size());
        for (const auto& gpu : inventory.adapters)
        {
            auto& candidate = candidates.emplace_back(OffscreenCandidate{gpu.info, {}});
            if (auto error = CheckCapabilities(gpu, candidate.rejectionReasons))
            {
                return {std::move(candidates), std::move(*error)};
            }
        }

        bool foundRequested = false;
        for (size_t i = 0; i < candidates.size(); ++i)
        {
            auto& candidate = candidates[i];
            const auto& gpu = inventory.adapters[i];
            if (requested && *requested != gpu.info.deviceUuid)
            {
                continue;
            }
            foundRequested = true;
            if (!candidate.rejectionReasons.empty())
            {
                continue;
            }
            auto state = std::make_unique<State>();
            auto created = CreateLogicalDevice(gpu);
            if (auto* error = std::get_if<RhiError>(&created))
            {
                return {std::move(candidates), std::move(*error)};
            }
            state->device = std::get<VkDevice>(created);
            auto readback = CheckReadbackMemory(gpu, state->device);
            if (auto* error = std::get_if<RhiError>(&readback))
            {
                return {std::move(candidates), std::move(*error)};
            }
            if (!std::get<bool>(readback))
            {
                candidate.rejectionReasons.emplace_back(
                    "transfer destination buffer has no compatible host-visible memory type");
                continue;
            }
            vkGetDeviceQueue(state->device, *gpu.info.graphicsQueueFamilyIndex, 0,
                             &state->graphicsQueue);
            if (!state->graphicsQueue)
            {
                return {std::move(candidates),
                        RhiError{"vkGetDeviceQueue",
                                 gpu.info.name + ": no graphics queue returned",
                                 {}}};
            }
            state->adapter = gpu.info;
            state->gpu = gpu.handle;
            state->instance = std::move(inventory.instance);
            return {std::move(candidates), OffscreenDevice(std::move(state))};
        }
        std::string reason = "no adapter meets the Step 0 offscreen requirements";
        if (requested)
        {
            reason = foundRequested
                         ? "requested adapter does not meet the Step 0 offscreen requirements"
                         : "requested adapter UUID not found";
        }
        return {std::move(candidates), RhiError{"adapter selection", std::move(reason), {}}};
    }
}
