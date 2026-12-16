#include "GeometryResidency.h"

#include <origo/core/DevAssert.h>

#include <algorithm>
#include <limits>
#include <map>

namespace origo::render::detail
{
    GeometryResidency::GeometryResidency(uint64_t sceneId, uint64_t graphicsQueue,
                                         GeometryStorageLayout storage)
        : m_SceneId(sceneId), m_GraphicsQueue(graphicsQueue), m_Storage(storage)
    {
        ORIGO_DEV_ASSERT(sceneId && graphicsQueue && storage.directoryBytes &&
                         storage.directoryBytes <= storage.sizeBytes);
    }

    GeometrySpace GeometryResidency::Measure(std::span<const Block> blocks) const noexcept
    {
        GeometrySpace space{.blockCapacityBytes = m_Storage.sizeBytes - m_Storage.directoryBytes};
        uint32_t cursor = m_Storage.directoryBytes;
        const auto gap = [&](uint32_t end)
        {
            space.freeBytes += end - cursor;
            space.largestFreeBytes = std::max(space.largestFreeBytes, end - cursor);
        };
        for (const auto& block : blocks)
        {
            const auto& allocation = block.allocation;
            gap(allocation.blockBaseBytes);
            cursor = allocation.blockBaseBytes + allocation.blockBytes;
            if (block.retiring)
            {
                space.retiringBytes += allocation.blockBytes;
            }
        }
        gap(m_Storage.sizeBytes);
        return space;
    }

    GeometrySpace GeometryResidency::GetSpace() const noexcept
    {
        return Measure(m_Blocks);
    }

    std::optional<GeometryAllocation> GeometryResidency::Find(GeometryId geometry) const noexcept
    {
        for (const auto& block : m_Blocks)
        {
            if (!block.retiring && block.allocation.geometry == geometry)
            {
                return block.allocation;
            }
        }
        return {};
    }

    std::optional<GeometryBlockRequest>
    GeometryResidency::Place(Candidate& candidate,
                             std::span<const GeometryBlockRequest> missing) const
    {
        for (const auto& request : missing)
        {
            uint32_t base = m_Storage.directoryBytes;
            auto next = candidate.blocks.begin();
            for (; next != candidate.blocks.end(); ++next)
            {
                const auto& allocation = next->allocation;
                if (request.blockBytes <= allocation.blockBaseBytes - base)
                {
                    break;
                }
                base = allocation.blockBaseBytes + allocation.blockBytes;
            }
            if (request.blockBytes > m_Storage.sizeBytes - base)
            {
                return request;
            }
            const GeometryAllocation allocation{request.geometry, base, request.blockBytes};
            candidate.blocks.insert(next, Block{allocation, 0, false});
            candidate.uploads.push_back(allocation);
        }
        return {};
    }

    std::variant<GeometryResidency::Reservation, ResidencyError>
    GeometryResidency::Prepare(std::span<const GeometryBlockRequest> reads,
                               std::span<const GeometryId> deletions)
    {
        const auto before = GetSpace();
        if (m_Pending)
        {
            return ResidencyError{ResidencyFailure::Busy, {}, before};
        }
        const auto validId = [&](GeometryId id)
        {
            return id.GetSceneId() == m_SceneId && id.GetGeneration() != 0 &&
                   id.GetSlot() < m_Storage.directoryBytes / sizeof(GeometryAddress);
        };
        if (m_Serial == std::numeric_limits<uint64_t>::max() ||
            !std::ranges::all_of(deletions, validId))
        {
            return ResidencyError{ResidencyFailure::InvalidRequest, {}, before};
        }

        // A slot has at most one version in the frozen scene. Collapse instance reads
        // before scanning the published allocations, including views with no uploads.
        std::map<uint32_t, GeometryBlockRequest> requested;
        for (const auto& read : reads)
        {
            const ResidencyError invalid{ResidencyFailure::InvalidRequest, read, before};
            if (!validId(read.geometry) || !read.blockBytes ||
                read.blockBytes % kGeometryBlockAlignment ||
                std::ranges::find(deletions, read.geometry) != deletions.end())
            {
                return invalid;
            }
            if (read.blockBytes > before.blockCapacityBytes)
            {
                return ResidencyError{ResidencyFailure::BlockTooLarge, read, before};
            }
            const auto [it, inserted] = requested.try_emplace(read.geometry.GetSlot(), read);
            if (!inserted &&
                (it->second.geometry != read.geometry || it->second.blockBytes != read.blockBytes))
            {
                return invalid;
            }
        }

        Candidate candidate{m_Blocks, {}};
        const auto deleting = [&](const Block& block)
        { return std::ranges::find(deletions, block.allocation.geometry) != deletions.end(); };
        for (auto& block : candidate.blocks)
        {
            block.retiring = block.retiring || deleting(block);
            const auto it = requested.find(block.allocation.geometry.GetSlot());
            if (it == requested.end())
            {
                continue;
            }
            const auto& read = it->second;
            if (block.retiring || block.allocation.geometry != read.geometry ||
                block.allocation.blockBytes != read.blockBytes)
            {
                return ResidencyError{ResidencyFailure::InvalidRequest, read, before};
            }
            // Zero marks a reader of this candidate whose point is not known yet.
            block.lastUse = 0;
            requested.erase(it);
        }

        std::vector<GeometryBlockRequest> missing;
        missing.reserve(requested.size());
        uint64_t totalBytes = 0;
        for (const auto& entry : requested)
        {
            missing.push_back(entry.second);
            totalBytes += entry.second.blockBytes;
        }
        std::ranges::sort(missing,
                          [](const GeometryBlockRequest& a, const GeometryBlockRequest& b)
                          {
                              return a.blockBytes != b.blockBytes
                                         ? a.blockBytes > b.blockBytes
                                         : a.geometry.GetSlot() < b.geometry.GetSlot();
                          });

        const auto failed = Place(candidate, missing);
        if (!failed)
        {
            m_Pending.emplace(std::move(candidate));
            return Reservation(this, ++m_Serial);
        }

        // Replay the entire sorted request against each hypothetical free list. A failed
        // first fit can leave earlier placements in the scratch candidate.
        const auto simulate = [&](std::vector<Block> blocks)
        {
            Candidate trial{std::move(blocks), {}};
            return !Place(trial, missing);
        };
        auto available = m_Blocks;
        uint64_t lastReader = 0;
        std::erase_if(available,
                      [&](const Block& block)
                      {
                          if (block.retiring)
                          {
                              lastReader = std::max(lastReader, block.lastUse);
                          }
                          return block.retiring;
                      });
        if (lastReader && simulate(available))
        {
            return ResidencyError{ResidencyFailure::Retry, *failed, before,
                                  SceneCompletionPoint{m_GraphicsQueue, lastReader}};
        }
        const auto removed = std::erase_if(available, deleting);
        const auto freeBytes = Measure(available).freeBytes;
        if (removed && simulate(std::move(available)))
        {
            return ResidencyError{ResidencyFailure::PublishRequired, *failed, before};
        }
        return ResidencyError{totalBytes > freeBytes ? ResidencyFailure::InsufficientCapacity
                                                     : ResidencyFailure::Fragmented,
                              *failed, before};
    }

    bool GeometryResidency::Owns(Reservation reservation) const noexcept
    {
        return m_Pending && reservation.m_Owner == this && reservation.m_Serial == m_Serial;
    }

    std::span<const GeometryAllocation>
    GeometryResidency::GetUploads(Reservation reservation) const noexcept
    {
        if (!Owns(reservation))
        {
            return {};
        }
        return m_Pending->uploads;
    }

    bool GeometryResidency::Cancel(Reservation reservation) noexcept
    {
        if (!Owns(reservation))
        {
            return false;
        }
        m_Pending.reset();
        return true;
    }

    bool GeometryResidency::Commit(Reservation reservation, SceneCompletionPoint point) noexcept
    {
        if (!Owns(reservation) || point.queue != m_GraphicsQueue ||
            point.value <= std::max(m_LastSubmitted, m_Completed))
        {
            return false;
        }
        for (auto& block : m_Pending->blocks)
        {
            if (!block.lastUse)
            {
                block.lastUse = point.value;
            }
        }
        m_LastSubmitted = point.value;
        m_Blocks.swap(m_Pending->blocks);
        m_Pending.reset();
        Reclaim();
        return true;
    }

    bool GeometryResidency::Collect(SceneCompletionPoint completed) noexcept
    {
        if (completed.queue != m_GraphicsQueue || completed.value < m_Completed)
        {
            return false;
        }
        m_Completed = completed.value;
        Reclaim();
        return true;
    }

    void GeometryResidency::Reclaim() noexcept
    {
        std::erase_if(m_Blocks, [this](const Block& block)
                      { return block.retiring && block.lastUse <= m_Completed; });
    }
}
