#pragma once

#include "SceneTablePlan.h"

#include <cstddef>

namespace origo::render::detail
{
    struct FrozenSceneUpdate;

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
