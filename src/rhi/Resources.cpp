#include "RhiState.h"

#include <limits>
#include <utility>

namespace origo::rhi
{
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
        if (!detail::IsColorTexture(desc) || desc.width > owner.backend->MaxColorExtent().width ||
            desc.height > owner.backend->MaxColorExtent().height)
        {
            return detail::UsageError("create texture", "unsupported texture description");
        }
        auto state = std::make_shared<Texture::State>(owner, desc);
        auto allocated = owner.backend->CreateTexture(desc);
        if (auto* error = std::get_if<RhiError>(&allocated))
        {
            return owner.RememberFault(std::move(*error));
        }
        state->backend = std::get<std::unique_ptr<detail::TextureBackend>>(std::move(allocated));
        return Texture(std::move(state));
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
        if (!sizeBytes || sizeBytes > owner.backend->MaxBufferSize() ||
            sizeBytes > std::numeric_limits<size_t>::max())
        {
            return detail::UsageError("create readback buffer", "unsupported buffer size");
        }
        auto state = std::make_shared<Buffer::State>(owner, sizeBytes);
        auto allocated = owner.backend->CreateReadbackBuffer(sizeBytes);
        if (auto* error = std::get_if<RhiError>(&allocated))
        {
            return owner.RememberFault(std::move(*error));
        }
        state->backend = std::get<std::unique_ptr<detail::BufferBackend>>(std::move(allocated));
        return Buffer(std::move(state));
    }

    std::variant<ReadbackBufferMapping, RhiError> Buffer::Map(const ReadbackRecord& record)
    {
        constexpr const char* operation = "map readback";
        if (!m_State)
        {
            return detail::UsageError(operation, "no buffer");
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
            return detail::UsageError(operation, "record is not this buffer's current copy");
        }
        if (state.mapped)
        {
            return detail::UsageError(operation, "buffer is already mapped");
        }
        if (!copy->completion || !copy->hostReadBarrier)
        {
            return detail::UsageError(operation, "copy has no submitted host-read barrier");
        }
        auto& queue = *owner.graphics.m_State;
        if (queue.pending && queue.batches.back().Uses(&state))
        {
            return detail::UsageError(operation, "buffer is referenced by a pending list");
        }
        if (state.lastSubmittedUse > queue.completed)
        {
            if (auto error = queue.Poll())
            {
                return std::move(*error);
            }
            if (state.lastSubmittedUse > queue.completed)
            {
                return detail::UsageError(operation, "buffer use has not completed");
            }
        }
        auto mapped = state.backend->Map(copy->layout.offsetBytes, copy->sizeBytes);
        if (auto* error = std::get_if<RhiError>(&mapped))
        {
            return owner.RememberFault(std::move(*error));
        }
        return ReadbackBufferMapping(m_State, std::get<std::span<const std::byte>>(mapped));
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
            m_State->backend->Unmap();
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
