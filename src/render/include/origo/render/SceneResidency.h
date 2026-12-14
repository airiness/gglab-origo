#pragma once

#include <origo/render/SceneObjectId.h>
#include <origo/rhi/Queue.h>

#include <cstdint>
#include <optional>

namespace origo::render
{
    enum class SceneResidencyFailure
    {
        BlockTooLarge,
        Retry,
        PublishRequired,
        InsufficientCapacity,
        Fragmented
    };

    struct SceneGeometryCapacity
    {
        // Block storage excludes the directory. All values precede the failed reservation.
        uint64_t blockCapacityBytes;
        uint64_t freeBytes;
        uint64_t largestFreeBytes;
        uint64_t retiringBytes;
    };

    struct SceneResidencyError
    {
        SceneResidencyFailure reason;
        GeometryId geometry;
        uint64_t requiredBlockBytes;
        SceneGeometryCapacity before;
        // Only Retry has a point. PublishRequired needs an explicit publication first.
        std::optional<rhi::SyncPoint> waitFor{};
    };
}
