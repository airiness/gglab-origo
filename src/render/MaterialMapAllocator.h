#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace origo::render::detail
{
    struct MaterialMapRange
    {
        uint32_t base = 0;
        uint32_t length = 0;

        [[nodiscard]] uint64_t End() const { return uint64_t{base} + length; }
        bool operator==(const MaterialMapRange&) const = default;
    };

    struct MaterialMapStats
    {
        uint32_t live = 0;
        uint32_t retiring = 0;
        uint32_t free = 0;
        uint32_t largestFreeRange = 0;
        uint32_t highWater = 0;
    };

    struct MaterialMapCounts
    {
        uint64_t findVisits = 0;
        uint64_t mergeVisits = 0;
        uint64_t statsVisits = 0;
        uint64_t allocations = 0;
        uint64_t resizes = 0;
        uint64_t releases = 0;
        uint64_t allocatedEntries = 0;
        uint64_t retiredEntries = 0;
        uint64_t reclaimedEntries = 0;
        uint64_t releaseReferenceVisits = 0;

        bool operator==(const MaterialMapCounts&) const = default;
    };

    class MaterialMapAllocator
    {
    public:
        explicit MaterialMapAllocator(uint32_t capacity);

        [[nodiscard]] std::optional<MaterialMapRange> Find(uint32_t length) const;
        [[nodiscard]] std::optional<MaterialMapRange> FindResize(MaterialMapRange current,
                                                                 uint32_t length) const;
        [[nodiscard]] MaterialMapStats GetStats() const;

        // An allocation or resize can split one segment at a new boundary.
        [[nodiscard]] bool ReserveEdit();
        void Allocate(MaterialMapRange range) noexcept;
        void Resize(MaterialMapRange current, MaterialMapRange resized) noexcept;
        void Release(MaterialMapRange range) noexcept;
        void Retain(MaterialMapRange range) noexcept;
        void ReleaseReference(MaterialMapRange range) noexcept;

#if !defined(ORIGO_DISABLE_PROFILING)
        bool BeginCounts() noexcept;
        [[nodiscard]] std::optional<MaterialMapCounts> EndCounts() noexcept;
#endif

        bool operator==(const MaterialMapAllocator& other) const
        {
            return m_HighWater == other.m_HighWater && m_Segments == other.m_Segments;
        }

    private:
        struct Segment
        {
            MaterialMapRange range;
            uint64_t references = 0;
            bool live = false;

            [[nodiscard]] bool IsFree() const { return !live && references == 0; }
            bool operator==(const Segment&) const = default;
        };

        [[nodiscard]] std::size_t FindBoundary(uint64_t base) const noexcept;
        void Split(uint64_t position) noexcept;
        void SetLive(MaterialMapRange range, bool live) noexcept;
        void MergeFree() noexcept;
        void FinishEdit() noexcept;

        [[nodiscard]] MaterialMapCounts* Counts() const noexcept
        {
#if defined(ORIGO_DISABLE_PROFILING)
            return nullptr;
#else
            return m_Counts ? &*m_Counts : nullptr;
#endif
        }

#if !defined(ORIGO_DISABLE_PROFILING)
        mutable std::optional<MaterialMapCounts> m_Counts;
#endif
        std::vector<Segment> m_Segments;
        uint32_t m_HighWater = 0;
    };
}
