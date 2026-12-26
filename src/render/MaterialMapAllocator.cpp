#include "MaterialMapAllocator.h"

#include <origo/core/DevAssert.h>

#include <algorithm>
#include <utility>

namespace origo::render::detail
{
    MaterialMapAllocator::MaterialMapAllocator(uint32_t capacity) : m_Segments{{{0, capacity}}}
    {
    }

#if !defined(ORIGO_DISABLE_PROFILING)
    bool MaterialMapAllocator::BeginCounts() noexcept
    {
        if (m_Counts)
        {
            return false;
        }
        m_Counts.emplace();
        return true;
    }

    std::optional<MaterialMapCounts> MaterialMapAllocator::EndCounts() noexcept
    {
        return std::exchange(m_Counts, std::nullopt);
    }
#endif

    std::optional<MaterialMapRange> MaterialMapAllocator::Find(uint32_t length) const
    {
        for (const auto& segment : m_Segments)
        {
            if (segment.IsFree() && length <= segment.range.length)
            {
                if (auto* counts = Counts())
                {
                    counts->findVisits += static_cast<size_t>(&segment - m_Segments.data()) + 1;
                }
                return MaterialMapRange{segment.range.base, length};
            }
        }
        if (auto* counts = Counts())
        {
            counts->findVisits += m_Segments.size();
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
        const auto right = FindBoundary(current.End());
        if (right < m_Segments.size() && m_Segments[right].IsFree() &&
            length - current.length <= m_Segments[right].range.length)
        {
            return MaterialMapRange{current.base, length};
        }
        return Find(length);
    }

    MaterialMapStats MaterialMapAllocator::GetStats() const
    {
        if (auto* counts = Counts())
        {
            counts->statsVisits += m_Segments.size();
        }
        MaterialMapStats stats{.highWater = m_HighWater};
        for (const auto& segment : m_Segments)
        {
            if (segment.live)
            {
                stats.live += segment.range.length;
            }
            else if (segment.IsFree())
            {
                stats.free += segment.range.length;
                stats.largestFreeRange = std::max(stats.largestFreeRange, segment.range.length);
            }
            else
            {
                stats.retiring += segment.range.length;
            }
        }
        return stats;
    }

    bool MaterialMapAllocator::ReserveEdit()
    {
        if (m_Segments.size() == m_Segments.max_size())
        {
            return false;
        }
        if (m_Segments.size() == m_Segments.capacity())
        {
            const auto growth =
                std::min(m_Segments.size(), m_Segments.max_size() - m_Segments.size());
            m_Segments.reserve(m_Segments.size() + growth);
        }
        return true;
    }

    std::size_t MaterialMapAllocator::FindBoundary(uint64_t base) const noexcept
    {
        const auto it = std::ranges::lower_bound(m_Segments, base, {}, [](const Segment& segment)
                                                 { return segment.range.base; });
        return static_cast<std::size_t>(it - m_Segments.begin());
    }

    void MaterialMapAllocator::Split(uint64_t position) noexcept
    {
        const auto right = FindBoundary(position);
        if ((right < m_Segments.size() && m_Segments[right].range.base == position) ||
            position == m_Segments.back().range.End())
        {
            return;
        }
        ORIGO_DEV_ASSERT(right != 0 && position < m_Segments[right - 1].range.End() &&
                         m_Segments.size() < m_Segments.capacity());
        auto& left = m_Segments[right - 1];
        Segment split = left;
        split.range = {static_cast<uint32_t>(position),
                       static_cast<uint32_t>(left.range.End() - position)};
        left.range.length -= split.range.length;
        m_Segments.insert(m_Segments.begin() + static_cast<std::ptrdiff_t>(right), split);
    }

    void MaterialMapAllocator::SetLive(MaterialMapRange range, bool live) noexcept
    {
        Split(range.base);
        Split(range.End());
        const auto end = FindBoundary(range.End());
        for (auto index = FindBoundary(range.base); index < end; ++index)
        {
            auto& segment = m_Segments[index];
            ORIGO_DEV_ASSERT(segment.live != live && (!live || segment.IsFree()));
            if (auto* counts = Counts())
            {
                if (live)
                {
                    counts->allocatedEntries += segment.range.length;
                }
                else if (segment.references)
                {
                    counts->retiredEntries += segment.range.length;
                }
                else
                {
                    counts->reclaimedEntries += segment.range.length;
                }
            }
            segment.live = live;
        }
    }

    void MaterialMapAllocator::MergeFree() noexcept
    {
        // Only free boundaries can disappear. All referenced range endpoints remain addressable.
        if (auto* counts = Counts())
        {
            counts->mergeVisits += m_Segments.size();
        }
        std::size_t count = 0;
        for (const auto segment : m_Segments)
        {
            if (count != 0 && segment.IsFree() && m_Segments[count - 1].IsFree())
            {
                m_Segments[count - 1].range.length += segment.range.length;
            }
            else
            {
                m_Segments[count++] = segment;
            }
        }
        m_Segments.resize(count);
    }

    void MaterialMapAllocator::FinishEdit() noexcept
    {
        MergeFree();
        const auto stats = GetStats();
        m_HighWater = std::max(m_HighWater, stats.live + stats.retiring);
    }

    void MaterialMapAllocator::Allocate(MaterialMapRange range) noexcept
    {
        if (auto* counts = Counts())
        {
            ++counts->allocations;
        }
        SetLive(range, true);
        FinishEdit();
    }

    void MaterialMapAllocator::Resize(MaterialMapRange current, MaterialMapRange resized) noexcept
    {
        if (auto* counts = Counts())
        {
            ++counts->resizes;
        }
        if (current.base != resized.base)
        {
            SetLive(resized, true);
            SetLive(current, false);
        }
        else if (resized.length > current.length)
        {
            SetLive({static_cast<uint32_t>(current.End()), resized.length - current.length}, true);
        }
        else if (resized.length < current.length)
        {
            SetLive({static_cast<uint32_t>(resized.End()), current.length - resized.length}, false);
        }
        FinishEdit();
    }

    void MaterialMapAllocator::Release(MaterialMapRange range) noexcept
    {
        if (auto* counts = Counts())
        {
            ++counts->releases;
        }
        SetLive(range, false);
        FinishEdit();
    }

    void MaterialMapAllocator::Retain(MaterialMapRange range) noexcept
    {
        const auto end = FindBoundary(range.End());
        for (auto index = FindBoundary(range.base); index < end; ++index)
        {
            auto& segment = m_Segments[index];
            ORIGO_DEV_ASSERT(!segment.IsFree());
            ++segment.references;
        }
    }

    void MaterialMapAllocator::ReleaseReference(MaterialMapRange range) noexcept
    {
        bool becameFree = false;
        const auto end = FindBoundary(range.End());
        for (auto index = FindBoundary(range.base); index < end; ++index)
        {
            auto& segment = m_Segments[index];
            ORIGO_DEV_ASSERT(segment.references != 0);
            --segment.references;
            becameFree |= segment.IsFree();
            if (auto* counts = Counts())
            {
                ++counts->releaseReferenceVisits;
                if (segment.IsFree())
                {
                    counts->reclaimedEntries += segment.range.length;
                }
            }
        }
        if (becameFree)
        {
            MergeFree();
        }
    }
}
