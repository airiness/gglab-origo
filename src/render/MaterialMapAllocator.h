#pragma once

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
        uint32_t free = 0;
        uint32_t largestFreeRange = 0;
        uint32_t highWater = 0;
    };

    class MaterialMapAllocator
    {
    public:
        explicit MaterialMapAllocator(uint32_t capacity);

        [[nodiscard]] std::optional<MaterialMapRange> Find(uint32_t length) const;
        [[nodiscard]] std::optional<MaterialMapRange> FindResize(MaterialMapRange current,
                                                                 uint32_t length) const;
        [[nodiscard]] MaterialMapStats GetStats() const;

        // Reserve before giving back a range, so accepting the edit cannot allocate.
        [[nodiscard]] bool ReserveRelease();
        void Allocate(MaterialMapRange range) noexcept;
        void Resize(MaterialMapRange current, MaterialMapRange resized) noexcept;
        void Release(MaterialMapRange range) noexcept;

        bool operator==(const MaterialMapAllocator&) const = default;

    private:
        void Take(MaterialMapRange range) noexcept;
        void GiveBack(MaterialMapRange range) noexcept;
        void UpdateLive(uint32_t removed, uint32_t added) noexcept;

        std::vector<MaterialMapRange> m_Free;
        uint32_t m_Live = 0;
        uint32_t m_HighWater = 0;
    };
}
