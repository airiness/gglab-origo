#include <origo/rendergraph/TransientPool.h>

#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <limits>

namespace origo::rendergraph
{
    namespace
    {
        bool Matches(const std::variant<TextureSpec, rhi::BufferDesc>& cached,
                     const std::variant<TextureSpec, rhi::BufferDesc>& requested)
        {
            if (const auto* texture = std::get_if<TextureSpec>(&cached))
            {
                const auto* other = std::get_if<TextureSpec>(&requested);
                return other && texture->mipCount == other->mipCount &&
                       texture->layerCount == other->layerCount &&
                       texture->texture.width == other->texture.width &&
                       texture->texture.height == other->texture.height &&
                       texture->texture.format == other->texture.format &&
                       texture->texture.usage == other->texture.usage;
            }
            const auto& buffer = std::get<rhi::BufferDesc>(cached);
            const auto* other = std::get_if<rhi::BufferDesc>(&requested);
            return other && buffer.sizeBytes == other->sizeBytes && buffer.usage == other->usage &&
                   buffer.memoryUsage == other->memoryUsage;
        }

        rhi::RhiError Unavailable(const char* reason)
        {
            return {"transient pool", reason, {}, rhi::RhiErrorKind::InvalidUsage};
        }
    }

    TransientPool::TransientPool(rhi::Device& device) : m_Device(&device)
    {
    }

    TransientPool::~TransientPool()
    {
        ORIGO_DEV_ASSERT(
            std::ranges::none_of(m_Entries, [](const auto& entry) { return entry->leased; }));
    }

    std::variant<bool, rhi::RhiError> TransientPool::IsIdle(Entry& entry)
    {
        if (entry.leased)
        {
            return false;
        }
        if (entry.lastUse)
        {
            auto status = m_Device->GetGraphicsQueue().Query(*entry.lastUse);
            if (auto* error = std::get_if<rhi::RhiError>(&status))
            {
                return std::move(*error);
            }
            if (std::get<rhi::CompletionStatus>(status) != rhi::CompletionStatus::Completed)
            {
                return false;
            }
            entry.lastUse.reset();
        }
        return true;
    }

    std::variant<TransientPool::Entry*, rhi::RhiError>
    TransientPool::Acquire(const PlannedResource& resource)
    {
        if (m_Faulted)
        {
            return Unavailable("the device faulted while a graph owned transient storage");
        }
        for (auto& candidate : m_Entries)
        {
            if (!Matches(candidate->spec, resource.spec))
            {
                continue;
            }
            auto idle = IsIdle(*candidate);
            if (auto* error = std::get_if<rhi::RhiError>(&idle))
            {
                return std::move(*error);
            }
            if (std::get<bool>(idle))
            {
                candidate->leased = true;
                return candidate.get();
            }
        }

        if (m_NextId == std::numeric_limits<uint64_t>::max())
        {
            return Unavailable("physical allocation IDs were exhausted");
        }
        auto entry = std::make_unique<Entry>();
        entry->id = m_NextId++;
        entry->spec = resource.spec;
        entry->leased = true;
        if (const auto* texture = std::get_if<TextureSpec>(&resource.spec))
        {
            if (texture->mipCount != 1 || texture->layerCount != 1)
            {
                return Unavailable("texture allocation requires one mip and one layer");
            }
            auto made = m_Device->CreateTexture(texture->texture);
            if (auto* error = std::get_if<rhi::RhiError>(&made))
            {
                return std::move(*error);
            }
            entry->physical = std::get<rhi::OwnedTexture>(std::move(made));
            entry->access.layout = rhi::ImageLayout::Undefined;
        }
        else
        {
            const auto& spec = std::get<rhi::BufferDesc>(resource.spec);
            if (spec.memoryUsage != rhi::MemoryUsage::GpuOnly)
            {
                return Unavailable("transient buffers must use GPU-only memory");
            }
            auto made = m_Device->CreateBuffer(spec);
            if (auto* error = std::get_if<rhi::RhiError>(&made))
            {
                return std::move(*error);
            }
            entry->physical = std::get<rhi::OwnedBuffer>(std::move(made));
        }
        m_Entries.push_back(std::move(entry));
        return m_Entries.back().get();
    }

    std::variant<size_t, rhi::RhiError> TransientPool::Trim()
    {
        if (m_Faulted)
        {
            return Unavailable("the device faulted while a graph owned transient storage");
        }
        size_t released = 0;
        for (auto entry = m_Entries.begin(); entry != m_Entries.end();)
        {
            auto idle = IsIdle(**entry);
            if (auto* error = std::get_if<rhi::RhiError>(&idle))
            {
                return std::move(*error);
            }
            if (std::get<bool>(idle))
            {
                entry = m_Entries.erase(entry);
                ++released;
            }
            else
            {
                ++entry;
            }
        }
        return released;
    }
}
