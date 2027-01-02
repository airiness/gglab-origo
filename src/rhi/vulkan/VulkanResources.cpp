#include "VulkanResources.h"

#include "VulkanDevice.h"
#include "VulkanResults.h"

#include <origo/core/EnumFlags.h>

#include <vk_mem_alloc.h>

#include <cstring>

namespace origo::rhi::vulkan
{
    Image::~Image()
    {
        if (!owner.retainNative && allocation)
        {
            for (const auto view : attachmentViews)
            {
                vkDestroyImageView(owner.device, view, nullptr);
            }
            vmaDestroyImage(owner.allocator, image, allocation);
        }
    }

    Buffer::~Buffer()
    {
        if (!owner.retainNative && allocation)
        {
            vmaDestroyBuffer(owner.allocator, buffer, allocation);
        }
    }

    std::variant<std::unique_ptr<detail::TextureBackend>, RhiError>
    Device::CreateTexture(const TextureDesc& desc)
    {
        auto state = std::make_unique<Image>(*this);
        const bool depth = desc.format == TextureFormat::D32Float;
        const bool colorAttachment = core::HasAnyFlags(desc.usage, TextureUsage::ColorAttachment);
        const char* name = desc.debugName.empty() ? (depth ? "depth texture" : "color texture")
                                                  : desc.debugName.c_str();
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
        image.extent = {desc.width, desc.height, 1};
        image.mipLevels = desc.mipCount;
        state->mipCount = desc.mipCount;
        image.arrayLayers = desc.layerCount;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        if (depth)
        {
            image.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            state->aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
        }
        if (colorAttachment)
        {
            image.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        }
        if (core::HasAnyFlags(desc.usage, TextureUsage::CopySource))
        {
            image.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        }
        if (core::HasAnyFlags(desc.usage, TextureUsage::CopyDestination))
        {
            image.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        }
        const bool sampled = core::HasAnyFlags(desc.usage, TextureUsage::Sampled);
        if (sampled)
        {
            image.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        }
        if (depth || sampled || desc.mipCount > 1 || desc.layerCount > 1)
        {
            VkImageFormatProperties properties{};
            const auto checked = vkGetPhysicalDeviceImageFormatProperties(
                gpu, image.format, image.imageType, image.tiling, image.usage, image.flags,
                &properties);
            if (checked == VK_ERROR_FORMAT_NOT_SUPPORTED)
            {
                return detail::UsageError("create texture",
                                          "texture format does not support the requested usage");
            }
            if (checked != VK_SUCCESS)
            {
                return Error("vkGetPhysicalDeviceImageFormatProperties", name, checked);
            }
            if (desc.width > properties.maxExtent.width ||
                desc.height > properties.maxExtent.height ||
                desc.mipCount > properties.maxMipLevels ||
                desc.layerCount > properties.maxArrayLayers ||
                !(properties.sampleCounts & VK_SAMPLE_COUNT_1_BIT))
            {
                return detail::UsageError("create texture",
                                          "texture exceeds the limits for the requested usage");
            }
        }
        VmaAllocationCreateInfo allocation{};
        allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        auto result = vmaCreateImage(allocator, &image, &allocation, &state->image,
                                     &state->allocation, nullptr);
        if (result != VK_SUCCESS)
        {
            return Error("vmaCreateImage", name, result);
        }
        if (!colorAttachment && !depth)
        {
            return state;
        }
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = state->image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = image.format;
        state->attachmentViews.reserve(size_t{desc.mipCount} * desc.layerCount);
        for (uint32_t layer = 0; layer < desc.layerCount; ++layer)
        {
            for (uint32_t mip = 0; mip < desc.mipCount; ++mip)
            {
                view.subresourceRange = {state->aspect, mip, 1, layer, 1};
                VkImageView handle = VK_NULL_HANDLE;
                result = vkCreateImageView(device, &view, nullptr, &handle);
                if (result != VK_SUCCESS)
                {
                    return Error("vkCreateImageView", name, result);
                }
                state->attachmentViews.push_back(handle);
            }
        }
        return state;
    }

    std::variant<std::unique_ptr<detail::BufferBackend>, RhiError>
    Device::CreateBuffer(const BufferDesc& desc)
    {
        auto state = std::make_unique<Buffer>(*this);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = desc.sizeBytes;
        if (core::HasAnyFlags(desc.usage, BufferUsage::CopySource))
        {
            info.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        }
        if (core::HasAnyFlags(desc.usage, BufferUsage::CopyDestination))
        {
            info.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        }
        if (core::HasAnyFlags(desc.usage, BufferUsage::ShaderRead | BufferUsage::ShaderReadWrite))
        {
            info.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        }
        if (core::HasAnyFlags(desc.usage, BufferUsage::IndirectArgument))
        {
            info.usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        }
        if (core::HasAnyFlags(desc.usage, BufferUsage::ConstantBuffer))
        {
            info.usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        }
        VmaAllocationCreateInfo allocation{};
        allocation.usage = VMA_MEMORY_USAGE_AUTO;
        switch (desc.memoryUsage)
        {
        case MemoryUsage::GpuOnly:
            allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
            break;
        case MemoryUsage::Upload:
            allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
            break;
        case MemoryUsage::Dynamic:
            allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
            allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
            break;
        case MemoryUsage::Readback:
            allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
            allocation.preferredFlags = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
            break;
        default:
            return detail::UsageError("create buffer", "unsupported buffer memory usage");
        }
        const auto result = vmaCreateBuffer(allocator, &info, &allocation, &state->buffer,
                                            &state->allocation, nullptr);
        if (result != VK_SUCCESS)
        {
            const char* name = desc.debugName.empty() ? "buffer" : desc.debugName.c_str();
            return Error("vmaCreateBuffer", name, result);
        }
        return state;
    }

    std::optional<RhiError> Buffer::Write(uint64_t offset, std::span<const std::byte> bytes)
    {
        void* mapped = nullptr;
        auto result = vmaMapMemory(owner.allocator, allocation, &mapped);
        if (result != VK_SUCCESS)
        {
            return Error("vmaMapMemory", "CPU-writable buffer", result);
        }
        std::memcpy(static_cast<std::byte*>(mapped) + offset, bytes.data(), bytes.size());
        result = vmaFlushAllocation(owner.allocator, allocation, offset, bytes.size());
        vmaUnmapMemory(owner.allocator, allocation);
        if (result != VK_SUCCESS)
        {
            return Error("vmaFlushAllocation", "CPU-writable buffer", result);
        }
        return {};
    }

    std::variant<std::span<const std::byte>, RhiError> Buffer::Map(uint64_t offset, size_t size,
                                                                   RhiErrorKind& failureKind)
    {
        void* mapped = nullptr;
        auto result = vmaMapMemory(owner.allocator, allocation, &mapped);
        if (result != VK_SUCCESS)
        {
            failureKind =
                result == VK_ERROR_DEVICE_LOST ? RhiErrorKind::DeviceLost : RhiErrorKind::Backend;
            return Error("vmaMapMemory", "readback buffer", result);
        }
        result = vmaInvalidateAllocation(owner.allocator, allocation, offset, size);
        if (result != VK_SUCCESS)
        {
            vmaUnmapMemory(owner.allocator, allocation);
            failureKind =
                result == VK_ERROR_DEVICE_LOST ? RhiErrorKind::DeviceLost : RhiErrorKind::Backend;
            return Error("vmaInvalidateAllocation", "readback buffer", result);
        }
        const auto* start = static_cast<const std::byte*>(mapped) + offset;
        return std::span<const std::byte>{start, size};
    }

    void Buffer::Unmap()
    {
        vmaUnmapMemory(owner.allocator, allocation);
    }
}
