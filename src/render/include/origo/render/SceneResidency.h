#pragma once

#include <origo/render/SceneObjectId.h>

namespace origo::render
{
    inline constexpr uint64_t kDefaultGeometryStorageBytes = 64 * 1024;

    struct GeometryBlockRequest
    {
        GeometryId geometry;
        uint32_t blockBytes;
    };

    struct GeometrySpace
    {
        // Excludes the address directory, even when the store is otherwise empty.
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
}
