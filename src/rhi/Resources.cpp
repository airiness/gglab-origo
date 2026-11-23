#include "RhiImpl.h"

#include <limits>
#include <utility>

namespace origo::rhi
{
    Texture::Texture(std::shared_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
        ++m_Impl->owner.liveChildren;
    }
    Texture::Texture(Texture&&) noexcept = default;

    Texture::~Texture()
    {
        if (m_Impl)
        {
            m_Impl->owner.CheckThread();
            --m_Impl->owner.liveChildren;
        }
    }

    TextureDesc Texture::GetDesc() const
    {
        m_Impl->owner.CheckThread();
        return m_Impl->desc;
    }

    std::variant<Texture, RhiError> Device::CreateTexture(const TextureDesc& desc)
    {
        auto& owner = *m_Impl;
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        if (!detail::IsColorTexture(desc) || desc.width > owner.backend->MaxColorExtent().width ||
            desc.height > owner.backend->MaxColorExtent().height)
        {
            return detail::UsageError("create texture", "unsupported texture description");
        }
        auto impl = std::make_shared<Texture::Impl>(owner, desc);
        auto allocated = owner.backend->CreateTexture(desc);
        if (auto* error = std::get_if<RhiError>(&allocated))
        {
            return owner.RememberFault(std::move(*error));
        }
        impl->backend = std::get<std::unique_ptr<detail::TextureBackend>>(std::move(allocated));
        return Texture(std::move(impl));
    }

    Buffer::Buffer(std::shared_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
        ++m_Impl->owner.liveChildren;
    }
    Buffer::Buffer(Buffer&&) noexcept = default;

    Buffer::~Buffer()
    {
        if (m_Impl)
        {
            m_Impl->owner.CheckThread();
            ORIGO_DEV_ASSERT(!m_Impl->mapped);
            --m_Impl->owner.liveChildren;
        }
    }

    std::variant<Buffer, RhiError> Device::CreateReadbackBuffer(uint64_t sizeBytes)
    {
        auto& owner = *m_Impl;
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        if (!sizeBytes || sizeBytes > owner.backend->MaxBufferSize() ||
            sizeBytes > std::numeric_limits<size_t>::max())
        {
            return detail::UsageError("create readback buffer", "unsupported buffer size");
        }
        auto impl = std::make_shared<Buffer::Impl>(owner, sizeBytes);
        auto allocated = owner.backend->CreateReadbackBuffer(sizeBytes);
        if (auto* error = std::get_if<RhiError>(&allocated))
        {
            return owner.RememberFault(std::move(*error));
        }
        impl->backend = std::get<std::unique_ptr<detail::BufferBackend>>(std::move(allocated));
        return Buffer(std::move(impl));
    }

    std::variant<ReadbackBufferMapping, RhiError> Buffer::Map(const ReadbackRecord& record)
    {
        constexpr const char* operation = "map readback";
        if (!m_Impl)
        {
            return detail::UsageError(operation, "no buffer");
        }
        auto& impl = *m_Impl;
        auto& owner = impl.owner;
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        const auto& copy = impl.latestCopy;
        if (record.m_BufferId != impl.id || !copy || record.m_Serial != copy->serial)
        {
            return detail::UsageError(operation, "record is not this buffer's current copy");
        }
        if (impl.mapped)
        {
            return detail::UsageError(operation, "buffer is already mapped");
        }
        if (!copy->completion || !copy->hostReadBarrier)
        {
            return detail::UsageError(operation, "copy has no submitted host-read barrier");
        }
        auto& queue = *owner.graphics.m_Impl;
        if (queue.pending && queue.batches.back().Uses(&impl))
        {
            return detail::UsageError(operation, "buffer is referenced by a pending list");
        }
        if (impl.lastSubmittedUse > queue.completed)
        {
            if (auto error = queue.Poll())
            {
                return std::move(*error);
            }
            if (impl.lastSubmittedUse > queue.completed)
            {
                return detail::UsageError(operation, "buffer use has not completed");
            }
        }
        auto mapped = impl.backend->Map(copy->layout.offsetBytes, copy->sizeBytes);
        if (auto* error = std::get_if<RhiError>(&mapped))
        {
            return owner.RememberFault(std::move(*error));
        }
        return ReadbackBufferMapping(m_Impl, std::get<std::span<const std::byte>>(mapped));
    }

    ReadbackBufferMapping::ReadbackBufferMapping(std::shared_ptr<Buffer::Impl> impl,
                                                 std::span<const std::byte> bytes)
        : m_Impl(std::move(impl)), m_Bytes(bytes)
    {
        m_Impl->mapped = true;
        ++m_Impl->owner.liveChildren;
    }

    ReadbackBufferMapping::ReadbackBufferMapping(ReadbackBufferMapping&& other) noexcept
        : m_Impl(std::move(other.m_Impl)), m_Bytes(std::exchange(other.m_Bytes, {}))
    {
    }

    ReadbackBufferMapping::~ReadbackBufferMapping()
    {
        if (m_Impl)
        {
            m_Impl->owner.CheckThread();
            m_Impl->backend->Unmap();
            m_Impl->mapped = false;
            --m_Impl->owner.liveChildren;
        }
    }

    TextureDesc ReadbackBufferMapping::GetTextureDesc() const
    {
        m_Impl->owner.CheckThread();
        return m_Impl->latestCopy->texture;
    }

    BufferImageLayout ReadbackBufferMapping::GetLayout() const
    {
        m_Impl->owner.CheckThread();
        return m_Impl->latestCopy->layout;
    }
}
