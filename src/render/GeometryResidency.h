#pragma once

#include "GeometryStorage.h"
#include "ScenePublication.h"

#include <variant>

namespace origo::render::detail
{
    struct GeometryBlockRequest
    {
        GeometryId geometry;
        uint32_t blockBytes;
    };

    struct GeometrySpace
    {
        uint32_t blockCapacityBytes = 0;
        uint32_t freeBytes = 0;
        uint32_t largestFreeBytes = 0;
        uint32_t retiringBytes = 0;
    };

    enum class ResidencyFailure
    {
        InvalidRequest,
        Busy,
        BlockTooLarge,
        Retry,
        PublishRequired,
        InsufficientCapacity,
        Fragmented
    };

    struct GeometryAllocation
    {
        GeometryId geometry;
        uint32_t blockBaseBytes;
        uint32_t blockBytes;
    };

    struct ResidencyError
    {
        ResidencyFailure reason;
        GeometryBlockRequest failed;
        GeometrySpace before;
        std::optional<SceneCompletionPoint> waitFor{};
    };

    // A session serializes candidates on one graphics queue. A reservation identifies the
    // whole set of new allocations, even if a later attempt reuses every offset and ID.
    class GeometryResidency
    {
    public:
        class Reservation
        {
            friend class GeometryResidency;
            Reservation(const GeometryResidency* owner, uint64_t serial)
                : m_Owner(owner), m_Serial(serial)
            {
            }

            const GeometryResidency* m_Owner;
            uint64_t m_Serial;
        };

        GeometryResidency(uint64_t sceneId, uint64_t graphicsQueue, GeometryStorageLayout storage);
        GeometryResidency(const GeometryResidency&) = delete;
        GeometryResidency& operator=(const GeometryResidency&) = delete;

        [[nodiscard]] GeometrySpace GetSpace() const noexcept;
        [[nodiscard]] std::optional<GeometryAllocation> Find(GeometryId geometry) const noexcept;

        // Reads include resident versions. Deletions take effect only at commit, even on
        // publications with no reads. All potentially allocating work happens in Prepare.
        [[nodiscard]] std::variant<Reservation, ResidencyError>
        Prepare(std::span<const GeometryBlockRequest> reads,
                std::span<const GeometryId> deletions = {});
        [[nodiscard]] std::span<const GeometryAllocation>
        GetUploads(Reservation reservation) const noexcept;
        [[nodiscard]] bool Cancel(Reservation reservation) noexcept;
        [[nodiscard]] bool Commit(Reservation reservation, SceneCompletionPoint point) noexcept;
        [[nodiscard]] bool Collect(SceneCompletionPoint completed) noexcept;

    private:
        struct Block
        {
            GeometryAllocation allocation;
            uint64_t lastUse;
            bool retiring;
        };

        struct Candidate
        {
            std::vector<Block> blocks;
            std::vector<GeometryAllocation> uploads;
        };

        [[nodiscard]] bool Owns(Reservation reservation) const noexcept;
        [[nodiscard]] GeometrySpace Measure(std::span<const Block> blocks) const noexcept;
        [[nodiscard]] std::optional<GeometryBlockRequest>
        Place(Candidate& candidate, std::span<const GeometryBlockRequest> missing) const;
        void Reclaim() noexcept;

        uint64_t m_SceneId;
        uint64_t m_GraphicsQueue;
        GeometryStorageLayout m_Storage;
        uint64_t m_Serial = 0;
        uint64_t m_LastSubmitted = 0;
        uint64_t m_Completed = 0;
        // Sorted occupied intervals imply all free ranges, including merged adjacent holes.
        std::vector<Block> m_Blocks;
        std::optional<Candidate> m_Pending;
    };
}
