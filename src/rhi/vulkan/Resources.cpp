#include "VulkanDevice.h"

#include <limits>
#include <utility>

namespace origo::rhi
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

    Texture::State::~State()
    {
        if (!owner.retainNative && !swapchainImage)
        {
            vkDestroyImageView(owner.device, view, nullptr);
            vkDestroyImage(owner.device, image, nullptr);
            vkFreeMemory(owner.device, memory, nullptr);
        }
    }

    Texture::Texture(std::shared_ptr<State> state) : m_State(std::move(state))
    {
        ++m_State->owner.liveChildren;
    }
    Texture::Texture(Texture&&) noexcept = default;

    Texture::~Texture()
    {
        if (m_State)
        {
            m_State->owner.CheckThread();
            --m_State->owner.liveChildren;
        }
    }

    TextureDesc Texture::GetDesc() const
    {
        m_State->owner.CheckThread();
        return m_State->desc;
    }

    std::variant<Texture, RhiError> Device::CreateTexture(const TextureDesc& desc)
    {
        auto& owner = *m_State;
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        if (!vulkan::IsColorTexture(desc) || desc.width > owner.maxColorExtent.width ||
            desc.height > owner.maxColorExtent.height)
        {
            return vulkan::UsageError("create texture", "unsupported texture description");
        }
        auto state = std::make_shared<Texture::State>(owner, desc);
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = VK_FORMAT_R8G8B8A8_UNORM;
        image.extent = {desc.width, desc.height, 1};
        image.mipLevels = 1;
        image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = vulkan::kColorTargetUsage;
        auto result = vkCreateImage(owner.device, &image, nullptr, &state->image);
        if (result != VK_SUCCESS)
        {
            state->image = VK_NULL_HANDLE;
            return owner.Error("vkCreateImage", "color texture", result);
        }
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(owner.device, state->image, &requirements);
        const auto type = vulkan::FindMemoryType(owner.memory, requirements.memoryTypeBits,
                                                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (!type)
        {
            return RhiError{"select memory type", "no compatible device-local texture memory", {}};
        }
        VkMemoryDedicatedAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        allocation.image = state->image;
        result = AllocateDedicatedMemory(owner.device, requirements.size, *type, allocation,
                                         state->memory);
        if (result != VK_SUCCESS)
        {
            return owner.Error("vkAllocateMemory", "color texture", result);
        }
        result = vkBindImageMemory(owner.device, state->image, state->memory, 0);
        if (result != VK_SUCCESS)
        {
            return owner.Error("vkBindImageMemory", "color texture", result);
        }
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = state->image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = image.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        result = vkCreateImageView(owner.device, &view, nullptr, &state->view);
        if (result != VK_SUCCESS)
        {
            state->view = VK_NULL_HANDLE;
            return owner.Error("vkCreateImageView", "color texture", result);
        }
        return Texture(std::move(state));
    }

    Buffer::State::~State()
    {
        if (!owner.retainNative)
        {
            vkDestroyBuffer(owner.device, buffer, nullptr);
            vkFreeMemory(owner.device, memory, nullptr);
        }
    }

    Buffer::Buffer(std::shared_ptr<State> state) : m_State(std::move(state))
    {
        ++m_State->owner.liveChildren;
    }
    Buffer::Buffer(Buffer&&) noexcept = default;

    Buffer::~Buffer()
    {
        if (m_State)
        {
            m_State->owner.CheckThread();
            ORIGO_DEV_ASSERT(!m_State->mapped);
            --m_State->owner.liveChildren;
        }
    }

    std::variant<Buffer, RhiError> Device::CreateReadbackBuffer(uint64_t sizeBytes)
    {
        auto& owner = *m_State;
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        if (!sizeBytes || sizeBytes > owner.maxBufferSize ||
            sizeBytes > std::numeric_limits<size_t>::max())
        {
            return vulkan::UsageError("create readback buffer", "unsupported buffer size");
        }
        auto state = std::make_shared<Buffer::State>(owner, sizeBytes);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = sizeBytes;
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        auto result = vkCreateBuffer(owner.device, &info, nullptr, &state->buffer);
        if (result != VK_SUCCESS)
        {
            state->buffer = VK_NULL_HANDLE;
            return owner.Error("vkCreateBuffer", "readback buffer", result);
        }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(owner.device, state->buffer, &requirements);
        const auto type = vulkan::FindMemoryType(owner.memory, requirements.memoryTypeBits,
                                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        if (!type)
        {
            return RhiError{"select memory type", "no compatible host-visible readback memory", {}};
        }
        state->coherent = (owner.memory.memoryTypes[*type].propertyFlags &
                           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
        VkMemoryDedicatedAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        allocation.buffer = state->buffer;
        result = AllocateDedicatedMemory(owner.device, requirements.size, *type, allocation,
                                         state->memory);
        if (result != VK_SUCCESS)
        {
            return owner.Error("vkAllocateMemory", "readback buffer", result);
        }
        result = vkBindBufferMemory(owner.device, state->buffer, state->memory, 0);
        if (result != VK_SUCCESS)
        {
            return owner.Error("vkBindBufferMemory", "readback buffer", result);
        }
        return Buffer(std::move(state));
    }

    std::variant<ReadbackBufferMapping, RhiError> Buffer::Map(const ReadbackRecord& record)
    {
        constexpr const char* operation = "map readback";
        if (!m_State)
        {
            return vulkan::UsageError(operation, "no buffer");
        }
        auto& state = *m_State;
        auto& owner = state.owner;
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        const auto& copy = state.latestCopy;
        if (record.m_BufferId != state.id || !copy || record.m_Serial != copy->serial)
        {
            return vulkan::UsageError(operation, "record is not this buffer's current copy");
        }
        if (state.mapped)
        {
            return vulkan::UsageError(operation, "buffer is already mapped");
        }
        if (!copy->completion || !copy->hostReadBarrier)
        {
            return vulkan::UsageError(operation, "copy has no submitted host-read barrier");
        }
        auto& queue = *owner.graphics.m_State;
        if (queue.pending && queue.batches.back().Uses(&state))
        {
            return vulkan::UsageError(operation, "buffer is referenced by a pending list");
        }
        if (state.lastSubmittedUse > queue.completed)
        {
            if (auto error = queue.Poll())
            {
                return std::move(*error);
            }
            if (state.lastSubmittedUse > queue.completed)
            {
                return vulkan::UsageError(operation, "buffer use has not completed");
            }
        }
        void* mapped = nullptr;
        auto result = vkMapMemory(owner.device, state.memory, 0, VK_WHOLE_SIZE, 0, &mapped);
        if (result != VK_SUCCESS)
        {
            return owner.Error("vkMapMemory", "readback buffer", result);
        }
        if (!state.coherent)
        {
            // The whole dedicated allocation includes the last non-coherent atom.
            VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            range.memory = state.memory;
            range.size = VK_WHOLE_SIZE;
            result = vkInvalidateMappedMemoryRanges(owner.device, 1, &range);
            if (result != VK_SUCCESS)
            {
                vkUnmapMemory(owner.device, state.memory);
                return owner.Error("vkInvalidateMappedMemoryRanges", "readback buffer", result);
            }
        }
        const auto* start = static_cast<const std::byte*>(mapped) + copy->layout.offsetBytes;
        return ReadbackBufferMapping(m_State, {start, copy->sizeBytes});
    }

    ReadbackBufferMapping::ReadbackBufferMapping(std::shared_ptr<Buffer::State> state,
                                                 std::span<const std::byte> bytes)
        : m_State(std::move(state)), m_Bytes(bytes)
    {
        m_State->mapped = true;
        ++m_State->owner.liveChildren;
    }

    ReadbackBufferMapping::ReadbackBufferMapping(ReadbackBufferMapping&& other) noexcept
        : m_State(std::move(other.m_State)), m_Bytes(std::exchange(other.m_Bytes, {}))
    {
    }

    ReadbackBufferMapping::~ReadbackBufferMapping()
    {
        if (m_State)
        {
            m_State->owner.CheckThread();
            vkUnmapMemory(m_State->owner.device, m_State->memory);
            m_State->mapped = false;
            --m_State->owner.liveChildren;
        }
    }

    TextureDesc ReadbackBufferMapping::GetTextureDesc() const
    {
        m_State->owner.CheckThread();
        return m_State->latestCopy->texture;
    }

    BufferImageLayout ReadbackBufferMapping::GetLayout() const
    {
        m_State->owner.CheckThread();
        return m_State->latestCopy->layout;
    }
}
