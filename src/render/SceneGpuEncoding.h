#pragma once

#include "SceneTablePlan.h"

#include <origo/math/Math.h>

#include <cstddef>
#include <span>

namespace origo::render::detail
{
    struct FrozenSceneUpdate;
    struct GeometryData;

    struct GeometryLayout
    {
        uint32_t indexOffsetBytes;
        uint32_t normalOffsetBytes;
        uint64_t sizeBytes;
    };

    [[nodiscard]] GeometryLayout GetGeometryLayout(const GeometryData& data) noexcept;
    void EncodeGeometryStreams(const GeometryData& data, const GeometryLayout& layout,
                               std::span<std::byte> bytes) noexcept;
    [[nodiscard]] shader::ColumnMajorFloat4x4 EncodeMatrix(const glm::mat4& matrix) noexcept;

    [[nodiscard]] SceneUpdateCounts CountSceneUpdates(const FrozenSceneUpdate& update);

    [[nodiscard]] SceneAbi::SceneRoot
    EncodeSceneRoot(const SceneTableAllocations& tables,
                    const std::array<uint32_t, kSceneTables.size()>& descriptors, uint64_t revision,
                    uint64_t serial);

    [[nodiscard]] std::vector<std::byte> EncodeSceneRootSlice(const SceneAbi::SceneRoot& root,
                                                              std::size_t sliceBytes);

    // The batch comes from PlanSceneScatter for this frozen update.
    [[nodiscard]] std::vector<std::byte> EncodeSceneScatterBatch(const FrozenSceneUpdate& update,
                                                                 const SceneScatterBatch& batch);
}
