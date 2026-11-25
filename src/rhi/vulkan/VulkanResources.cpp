#include "VulkanResources.h"

#include "VulkanDevice.h"
#include "VulkanResults.h"

#include <vk_mem_alloc.h>

namespace origo::rhi::vulkan
{
    ColorImage::~ColorImage()
    {
        if (!owner.retainNative && allocation)
        {
            vkDestroyImageView(owner.device, view, nullptr);
            vmaDestroyImage(owner.allocator, image, allocation);
        }
    }

    ReadbackBuffer::~ReadbackBuffer()
    {
        if (!owner.retainNative && allocation)
        {
            vmaDestroyBuffer(owner.allocator, buffer, allocation);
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
        VmaAllocationCreateInfo allocation{};
        allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        auto result = vmaCreateImage(allocator, &image, &allocation, &state->image,
                                     &state->allocation, nullptr);
        if (result != VK_SUCCESS)
        {
            return Error("vmaCreateImage", "color texture", result);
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
        VmaAllocationCreateInfo allocation{};
        allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
        allocation.usage = VMA_MEMORY_USAGE_AUTO;
        allocation.preferredFlags = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        const auto result = vmaCreateBuffer(allocator, &info, &allocation, &state->buffer,
                                            &state->allocation, nullptr);
        if (result != VK_SUCCESS)
        {
            return Error("vmaCreateBuffer", "readback buffer", result);
        }
        return state;
    }

    std::variant<std::span<const std::byte>, RhiError> ReadbackBuffer::Map(uint64_t offset,
                                                                           size_t size)
    {
        void* mapped = nullptr;
        auto result = vmaMapMemory(owner.allocator, allocation, &mapped);
        if (result != VK_SUCCESS)
        {
            return Error("vmaMapMemory", "readback buffer", result);
        }
        result = vmaInvalidateAllocation(owner.allocator, allocation, offset, size);
        if (result != VK_SUCCESS)
        {
            vmaUnmapMemory(owner.allocator, allocation);
            return Error("vmaInvalidateAllocation", "readback buffer", result);
        }
        const auto* start = static_cast<const std::byte*>(mapped) + offset;
        return std::span<const std::byte>{start, size};
    }

    void ReadbackBuffer::Unmap()
    {
        vmaUnmapMemory(owner.allocator, allocation);
    }
}
