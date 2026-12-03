#include "MaterialMapAllocator.h"

#include <origo/core/DevAssert.h>

#include <algorithm>
#include <iterator>

namespace origo::render::detail
{
    MaterialMapAllocator::MaterialMapAllocator(uint32_t capacity) : m_Free{{0, capacity}}
    {
    }

    std::optional<MaterialMapRange> MaterialMapAllocator::Find(uint32_t length) const
    {
        for (const auto& range : m_Free)
        {
            if (length <= range.length)
            {
                return MaterialMapRange{range.base, length};
            }
        }
        return std::nullopt;
    }

    std::optional<MaterialMapRange> MaterialMapAllocator::FindResize(MaterialMapRange current,
                                                                     uint32_t length) const
    {
        if (length <= current.length)
        {
            return MaterialMapRange{current.base, length};
        }
        const auto right =
            std::ranges::lower_bound(m_Free, current.End(), {}, &MaterialMapRange::base);
        if (right != m_Free.end() && right->base == current.End() &&
            length - current.length <= right->length)
        {
            return MaterialMapRange{current.base, length};
        }
        return Find(length);
    }

    MaterialMapStats MaterialMapAllocator::GetStats() const
    {
        MaterialMapStats stats{.live = m_Live, .highWater = m_HighWater};
        for (const auto& range : m_Free)
        {
            stats.free += range.length;
            stats.largestFreeRange = std::max(stats.largestFreeRange, range.length);
        }
        return stats;
    }

    bool MaterialMapAllocator::ReserveRelease()
    {
        if (m_Free.size() == m_Free.max_size())
        {
            return false;
        }
        if (m_Free.size() == m_Free.capacity())
        {
            const auto growth = std::min(m_Free.size() + 1, m_Free.max_size() - m_Free.size());
            m_Free.reserve(m_Free.size() + growth);
        }
        return true;
    }

    void MaterialMapAllocator::Take(MaterialMapRange range) noexcept
    {
        const auto free = std::ranges::lower_bound(m_Free, range.base, {}, &MaterialMapRange::base);
        ORIGO_DEV_ASSERT(free != m_Free.end() && free->base == range.base &&
                         free->length >= range.length);
        if (free->length == range.length)
        {
            m_Free.erase(free);
        }
        else
        {
            free->base = static_cast<uint32_t>(range.End());
            free->length -= range.length;
        }
    }

    void MaterialMapAllocator::GiveBack(MaterialMapRange range) noexcept
    {
        const auto right =
            std::ranges::lower_bound(m_Free, range.base, {}, &MaterialMapRange::base);
        ORIGO_DEV_ASSERT(right == m_Free.end() || range.End() <= right->base);
        if (right != m_Free.begin())
        {
            const auto left = std::prev(right);
            ORIGO_DEV_ASSERT(left->End() <= range.base);
            if (left->End() == range.base)
            {
                left->length += range.length;
                if (right != m_Free.end() && left->End() == right->base)
                {
                    left->length += right->length;
                    m_Free.erase(right);
                }
                return;
            }
        }
        if (right != m_Free.end() && range.End() == right->base)
        {
            right->base = range.base;
            right->length += range.length;
            return;
        }
        ORIGO_DEV_ASSERT(m_Free.size() < m_Free.capacity());
        m_Free.insert(right, range);
    }

    void MaterialMapAllocator::Allocate(MaterialMapRange range) noexcept
    {
        Take(range);
        UpdateLive(0, range.length);
    }

    void MaterialMapAllocator::Resize(MaterialMapRange current, MaterialMapRange resized) noexcept
    {
        if (resized.base != current.base)
        {
            Take(resized);
            GiveBack(current);
        }
        else if (resized.length > current.length)
        {
            Take({static_cast<uint32_t>(current.End()), resized.length - current.length});
        }
        else if (resized.length < current.length)
        {
            GiveBack({static_cast<uint32_t>(resized.End()), current.length - resized.length});
        }
        UpdateLive(current.length, resized.length);
    }

    void MaterialMapAllocator::Release(MaterialMapRange range) noexcept
    {
        GiveBack(range);
        UpdateLive(range.length, 0);
    }

    void MaterialMapAllocator::UpdateLive(uint32_t removed, uint32_t added) noexcept
    {
        m_Live = m_Live - removed + added;
        m_HighWater = std::max(m_HighWater, m_Live);
    }
}
