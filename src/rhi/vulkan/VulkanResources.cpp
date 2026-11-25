#include "VulkanResources.h"

#include "VulkanDevice.h"
#include "VulkanResults.h"

namespace origo::rhi::vulkan
{
    namespace
    {
        VkResult AllocateDedicatedMemory(VkDevice device, VkDeviceSize size, uint32_t memoryType,
                                         const VkMemoryDedicatedAllocateInfo& resource,
                                         VkDeviceMemory& memory)
        {
            VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            info.pNext = &resource;
            info.allocationSize = size;
            info.memoryTypeIndex = memoryType;
            VkDeviceMemory allocation = VK_NULL_HANDLE;
            const auto result = vkAllocateMemory(device, &info, nullptr, &allocation);
            if (result == VK_SUCCESS)
            {
                memory = allocation;
            }
            return result;
        }
    }

    std::optional<uint32_t> FindMemoryType(const VkPhysicalDeviceMemoryProperties& memory,
                                           uint32_t allowedTypes, VkMemoryPropertyFlags required)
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

    ColorImage::~ColorImage()
    {
        if (!owner.retainNative && !borrowed)
        {
            vkDestroyImageView(owner.device, view, nullptr);
            vkDestroyImage(owner.device, image, nullptr);
            vkFreeMemory(owner.device, memory, nullptr);
        }
    }

    ReadbackBuffer::~ReadbackBuffer()
    {
        if (!owner.retainNative)
        {
            vkDestroyBuffer(owner.device, buffer, nullptr);
            vkFreeMemory(owner.device, memory, nullptr);
        }
    }

    std::variant<std::unique_ptr<detail::TextureBackend>, RhiError>
    Device::CreateTexture(const TextureDesc& desc)
    {
        auto state = std::make_unique<ColorImage>(*this);
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = VK_FORMAT_R8G8B8A8_UNORM;
        image.extent = {desc.width, desc.height, 1};
        image.mipLevels = 1;
        image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = vulkan::kColorTargetUsage;
        auto result = vkCreateImage(device, &image, nullptr, &state->image);
        if (result != VK_SUCCESS)
        {
            state->image = VK_NULL_HANDLE;
            return Error("vkCreateImage", "color texture", result);
        }
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, state->image, &requirements);
        const auto type = vulkan::FindMemoryType(memory, requirements.memoryTypeBits,
                                                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (!type)
        {
            return RhiError{"select memory type", "no compatible device-local texture memory", {}};
        }
        VkMemoryDedicatedAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        allocation.image = state->image;
        result =
            AllocateDedicatedMemory(device, requirements.size, *type, allocation, state->memory);
        if (result != VK_SUCCESS)
        {
            return Error("vkAllocateMemory", "color texture", result);
        }
        result = vkBindImageMemory(device, state->image, state->memory, 0);
        if (result != VK_SUCCESS)
        {
            return Error("vkBindImageMemory", "color texture", result);
        }
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = state->image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = image.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        result = vkCreateImageView(device, &view, nullptr, &state->view);
        if (result != VK_SUCCESS)
        {
            state->view = VK_NULL_HANDLE;
            return Error("vkCreateImageView", "color texture", result);
        }
        return state;
    }

    std::variant<std::unique_ptr<detail::BufferBackend>, RhiError>
    Device::CreateReadbackBuffer(uint64_t sizeBytes)
    {
        auto state = std::make_unique<ReadbackBuffer>(*this);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = sizeBytes;
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        auto result = vkCreateBuffer(device, &info, nullptr, &state->buffer);
        if (result != VK_SUCCESS)
        {
            state->buffer = VK_NULL_HANDLE;
            return Error("vkCreateBuffer", "readback buffer", result);
        }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, state->buffer, &requirements);
        const auto type = vulkan::FindMemoryType(memory, requirements.memoryTypeBits,
                                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        if (!type)
        {
            return RhiError{"select memory type", "no compatible host-visible readback memory", {}};
        }
        state->coherent =
            (memory.memoryTypes[*type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        VkMemoryDedicatedAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        allocation.buffer = state->buffer;
        result =
            AllocateDedicatedMemory(device, requirements.size, *type, allocation, state->memory);
        if (result != VK_SUCCESS)
        {
            return Error("vkAllocateMemory", "readback buffer", result);
        }
        result = vkBindBufferMemory(device, state->buffer, state->memory, 0);
        if (result != VK_SUCCESS)
        {
            return Error("vkBindBufferMemory", "readback buffer", result);
        }
        return state;
    }

    std::variant<std::span<const std::byte>, RhiError> ReadbackBuffer::Map(uint64_t offset,
                                                                           size_t size)
    {
        void* mapped = nullptr;
        auto result = vkMapMemory(owner.device, memory, 0, VK_WHOLE_SIZE, 0, &mapped);
        if (result != VK_SUCCESS)
        {
            return Error("vkMapMemory", "readback buffer", result);
        }
        if (!coherent)
        {
            // The whole dedicated allocation includes the last non-coherent atom.
            VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            range.memory = memory;
            range.size = VK_WHOLE_SIZE;
            result = vkInvalidateMappedMemoryRanges(owner.device, 1, &range);
            if (result != VK_SUCCESS)
            {
                vkUnmapMemory(owner.device, memory);
                return Error("vkInvalidateMappedMemoryRanges", "readback buffer", result);
            }
        }
        const auto* start = static_cast<const std::byte*>(mapped) + offset;
        return std::span<const std::byte>{start, size};
    }

    void ReadbackBuffer::Unmap()
    {
        vkUnmapMemory(owner.device, memory);
    }
}
