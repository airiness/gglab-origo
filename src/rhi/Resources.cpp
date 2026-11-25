#include "RhiImpl.h"

#include <limits>
#include <utility>

namespace origo::rhi
{
    void detail::DeviceResources::AddBorrow()
    {
        ++owner.liveChildren;
    }

    void detail::DeviceResources::Release(TextureHandle handle) noexcept
    {
        owner.CheckThread();
        textures.Retire(handle, ReclaimThrough());
        --owner.liveChildren;
    }

    void detail::DeviceResources::Release(BufferHandle handle) noexcept
    {
        owner.CheckThread();
        buffers.Retire(handle, ReclaimThrough());
        --owner.liveChildren;
    }

    void detail::DeviceResources::Unmap(BufferHandle handle) noexcept
    {
        owner.CheckThread();
        auto& buffer = buffers.BorrowedSlot(handle);
        buffer.backend->Unmap();
        buffer.mapped = false;
        --owner.liveChildren;
        Collect();
    }

    void detail::DeviceResources::Collect()
    {
        if (const auto value = ReclaimThrough())
        {
            textures.Collect(*value);
            buffers.Collect(*value);
        }
    }

    std::optional<uint64_t> detail::DeviceResources::ReclaimThrough() const
    {
        if (retained)
        {
            return {};
        }
        return lost ? std::numeric_limits<uint64_t>::max() : completed;
    }

    OwnedTexture::OwnedTexture(detail::DeviceResources& resources, TextureHandle handle)
        : m_Resources(&resources), m_Handle(handle)
    {
        resources.AddBorrow();
    }

    OwnedTexture::OwnedTexture(OwnedTexture&& other) noexcept
        : m_Resources(std::exchange(other.m_Resources, nullptr)),
          m_Handle(std::exchange(other.m_Handle, {}))
    {
    }

    OwnedTexture& OwnedTexture::operator=(OwnedTexture&& other) noexcept
    {
        if (this != &other)
        {
            Reset();
            m_Resources = std::exchange(other.m_Resources, nullptr);
            m_Handle = std::exchange(other.m_Handle, {});
        }
        return *this;
    }

    OwnedTexture::~OwnedTexture()
    {
        Reset();
    }

    void OwnedTexture::Reset() noexcept
    {
        if (auto* resources = std::exchange(m_Resources, nullptr))
        {
            resources->Release(std::exchange(m_Handle, {}));
        }
    }

    std::variant<OwnedTexture, RhiError> Device::CreateTexture(const TextureDesc& desc)
    {
        constexpr const char* operation = "create texture";
        auto& owner = *m_Impl;
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        const auto extent = owner.backend->MaxColorExtent();
        if (!detail::IsColorTexture(desc) || desc.width > extent.width ||
            desc.height > extent.height)
        {
            return detail::UsageError(operation, "unsupported texture description");
        }
        auto& registry = owner.resources.textures;
        const auto index = registry.Reserve();
        if (!index)
        {
            return RhiError{operation, "texture slots are exhausted"};
        }
        auto allocated = owner.backend->CreateTexture(desc);
        if (auto* error = std::get_if<RhiError>(&allocated))
        {
            registry.Discard(index);
            return owner.RememberFault(std::move(*error));
        }
        detail::TextureSlot slot;
        slot.desc = desc;
        slot.backend = std::get<std::unique_ptr<detail::TextureBackend>>(std::move(allocated));
        return OwnedTexture(owner.resources, registry.Publish(index, std::move(slot)));
    }

    std::variant<TextureDesc, RhiError> Device::GetTextureDesc(TextureHandle handle) const
    {
        auto& owner = *m_Impl;
        owner.CheckThread();
        if (const auto* texture = owner.resources.textures.Find(handle))
        {
            return texture->desc;
        }
        return detail::UsageError("query texture description", "texture handle is invalid");
    }

    OwnedBuffer::OwnedBuffer(detail::DeviceResources& resources, BufferHandle handle)
        : m_Resources(&resources), m_Handle(handle)
    {
        resources.AddBorrow();
    }

    OwnedBuffer::OwnedBuffer(OwnedBuffer&& other) noexcept
        : m_Resources(std::exchange(other.m_Resources, nullptr)),
          m_Handle(std::exchange(other.m_Handle, {}))
    {
    }

    OwnedBuffer& OwnedBuffer::operator=(OwnedBuffer&& other) noexcept
    {
        if (this != &other)
        {
            Reset();
            m_Resources = std::exchange(other.m_Resources, nullptr);
            m_Handle = std::exchange(other.m_Handle, {});
        }
        return *this;
    }

    OwnedBuffer::~OwnedBuffer()
    {
        Reset();
    }

    void OwnedBuffer::Reset() noexcept
    {
        if (auto* resources = std::exchange(m_Resources, nullptr))
        {
            resources->Release(std::exchange(m_Handle, {}));
        }
    }

    std::variant<OwnedBuffer, RhiError> Device::CreateReadbackBuffer(uint64_t sizeBytes)
    {
        constexpr const char* operation = "create readback buffer";
        auto& owner = *m_Impl;
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        if (!sizeBytes || sizeBytes > owner.backend->MaxBufferSize() ||
            sizeBytes > std::numeric_limits<size_t>::max())
        {
            return detail::UsageError(operation, "unsupported buffer size");
        }
        auto& registry = owner.resources.buffers;
        const auto index = registry.Reserve();
        if (!index)
        {
            return RhiError{operation, "buffer slots are exhausted"};
        }
        auto allocated = owner.backend->CreateReadbackBuffer(sizeBytes);
        if (auto* error = std::get_if<RhiError>(&allocated))
        {
            registry.Discard(index);
            return owner.RememberFault(std::move(*error));
        }
        detail::BufferSlot slot;
        slot.sizeBytes = sizeBytes;
        slot.backend = std::get<std::unique_ptr<detail::BufferBackend>>(std::move(allocated));
        return OwnedBuffer(owner.resources, registry.Publish(index, std::move(slot)));
    }

    std::variant<ReadbackBufferMapping, RhiError> Device::MapReadback(BufferHandle handle,
                                                                      const ReadbackRecord& record)
    {
        constexpr const char* operation = "map readback";
        auto& owner = *m_Impl;
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        auto* buffer = owner.resources.buffers.Find(handle);
        if (!buffer)
        {
            return detail::UsageError(operation, "buffer handle is invalid");
        }
        const auto& copy = buffer->latestCopy;
        if (record.m_Buffer != handle || !copy || record.m_Serial != copy->serial)
        {
            return detail::UsageError(operation, "record is not this buffer's current copy");
        }
        if (buffer->mapped)
        {
            return detail::UsageError(operation, "buffer is already mapped");
        }
        if (!copy->completion || !copy->hostReadBarrier)
        {
            return detail::UsageError(operation, "copy has no submitted host-read barrier");
        }
        if (buffer->pending)
        {
            return detail::UsageError(operation, "buffer is referenced by a pending list");
        }
        auto& queue = *owner.graphics.m_Impl;
        if (buffer->lastSubmittedUse > queue.LastCompleted())
        {
            if (auto error = queue.Poll())
            {
                return std::move(*error);
            }
            if (buffer->lastSubmittedUse > queue.LastCompleted())
            {
                return detail::UsageError(operation, "buffer use has not completed");
            }
        }
        auto mapped = buffer->backend->Map(copy->layout.offsetBytes, copy->sizeBytes);
        if (auto* error = std::get_if<RhiError>(&mapped))
        {
            return owner.RememberFault(std::move(*error));
        }
        buffer->mapped = true;
        owner.resources.AddBorrow();
        return ReadbackBufferMapping(owner.resources, handle, copy->texture, copy->layout,
                                     std::get<std::span<const std::byte>>(mapped));
    }

    ReadbackBufferMapping::ReadbackBufferMapping(detail::DeviceResources& resources,
                                                 BufferHandle handle, TextureDesc texture,
                                                 BufferImageLayout layout,
                                                 std::span<const std::byte> bytes)
        : m_Resources(&resources), m_Handle(handle), m_Texture(texture), m_Layout(layout),
          m_Bytes(bytes)
    {
    }

    ReadbackBufferMapping::ReadbackBufferMapping(ReadbackBufferMapping&& other) noexcept
        : m_Resources(std::exchange(other.m_Resources, nullptr)), m_Handle(other.m_Handle),
          m_Texture(other.m_Texture), m_Layout(other.m_Layout),
          m_Bytes(std::exchange(other.m_Bytes, {}))
    {
    }

    ReadbackBufferMapping::~ReadbackBufferMapping()
    {
        if (m_Resources)
        {
            m_Resources->Unmap(m_Handle);
        }
    }

    TextureDesc ReadbackBufferMapping::GetTextureDesc() const
    {
        return m_Texture;
    }

    BufferImageLayout ReadbackBufferMapping::GetLayout() const
    {
        return m_Layout;
    }
}
