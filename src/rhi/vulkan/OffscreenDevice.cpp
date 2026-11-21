#include <origo/rhi/OffscreenDevice.h>

#include "OffscreenTarget.h"
#include "VulkanGraphics.h"
#include "VulkanInstance.h"

#include <cstdio>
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

    std::optional<RhiError> vulkan::CheckColorReadback(const PhysicalAdapter& gpu,
                                                       std::vector<std::string>& reasons)
    {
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

    struct OffscreenDevice::State
    {
        explicit State(Instance::State& owner) : instance(owner) {}

        ~State()
        {
            ORIGO_DEV_ASSERT(instance->ownerThread == std::this_thread::get_id());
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
                    instance->retainUntilExit = true;
                    return;
                }
                target.reset();
            }
            if (device)
            {
                vkDestroyDevice(device, nullptr);
            }
        }

        vulkan::Borrowed<Instance::State> instance;
        VkPhysicalDevice gpu = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkQueue graphicsQueue = VK_NULL_HANDLE;
        uint32_t queueFamilyIndex = 0;
        std::unique_ptr<vulkan::OffscreenTarget> target;
        AdapterInfo adapter;
    };

    OffscreenDevice::OffscreenDevice(std::unique_ptr<State> state) : m_State(std::move(state))
    {
    }
    OffscreenDevice::OffscreenDevice(OffscreenDevice&&) noexcept = default;
    OffscreenDevice::~OffscreenDevice() = default;

    const AdapterInfo& OffscreenDevice::GetAdapterInfo() const
    {
        ORIGO_DEV_ASSERT(m_State->instance->ownerThread == std::this_thread::get_id());
        return m_State->adapter;
    }

    std::variant<OffscreenReadback, RhiError>
    OffscreenDevice::ClearAndReadBack(const std::array<float, 4>& clearColor)
    {
        ORIGO_DEV_ASSERT(m_State->instance->ownerThread == std::this_thread::get_id());
        if (!m_State->target)
        {
            auto target = std::make_unique<vulkan::OffscreenTarget>(m_State->device);
            if (auto error = target->Initialize(m_State->gpu, m_State->queueFamilyIndex))
            {
                return std::move(*error);
            }
            m_State->target = std::move(target);
        }
        return m_State->target->ClearAndReadBack(m_State->graphicsQueue, clearColor);
    }

    std::variant<OffscreenDevice, AdapterRejection, RhiError>
    OffscreenDevice::Create(Instance& instance, const AdapterId& adapter)
    {
        auto& owner = *instance.m_State;
        ORIGO_DEV_ASSERT(owner.ownerThread == std::this_thread::get_id());
        auto found = owner.FindAdapter(adapter);
        if (auto* error = std::get_if<RhiError>(&found))
        {
            return std::move(*error);
        }
        const auto& gpu = std::get<vulkan::PhysicalAdapter>(found);
        if (!gpu.graphicsQueueFamilyIndex)
        {
            return RhiError{"offscreen device", gpu.info.name + ": no graphics queue family", {}};
        }
        const uint32_t queueFamilyIndex = *gpu.graphicsQueueFamilyIndex;
        auto state = std::make_unique<State>(owner);
        auto created = vulkan::CreateGraphicsDevice(gpu, queueFamilyIndex);
        if (auto* error = std::get_if<RhiError>(&created))
        {
            return std::move(*error);
        }
        state->device = std::get<VkDevice>(created);
        auto readback = CheckReadbackMemory(gpu, state->device);
        if (auto* error = std::get_if<RhiError>(&readback))
        {
            return std::move(*error);
        }
        if (!std::get<bool>(readback))
        {
            return AdapterRejection{
                {"transfer destination buffer has no compatible host-visible memory type"}};
        }
        vkGetDeviceQueue(state->device, queueFamilyIndex, 0, &state->graphicsQueue);
        if (!state->graphicsQueue)
        {
            return RhiError{"vkGetDeviceQueue", gpu.info.name + ": no graphics queue returned", {}};
        }
        state->adapter = gpu.info;
        state->gpu = gpu.handle;
        state->queueFamilyIndex = queueFamilyIndex;
        return OffscreenDevice(std::move(state));
    }
}
