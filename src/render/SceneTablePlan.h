#pragma once

#include "shaders/SceneLayout.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

namespace origo::render
{
    struct SceneDesc;
}

namespace origo::render::detail
{
    enum class SceneTable
    {
        Instance,
        Geometry,
        Material,
        MaterialMap
    };

    inline constexpr uint32_t kSceneMaxDispatchGroupsX = 65535;
    inline constexpr std::array kSceneTables{SceneTable::Instance, SceneTable::Geometry,
                                             SceneTable::Material, SceneTable::MaterialMap};

    struct SceneStorageLimits
    {
        uint64_t maxStorageRangeBytes;
        uint64_t storageOffsetAlignmentBytes;
        uint64_t maxConstantRangeBytes;
        uint64_t constantOffsetAlignmentBytes;
        uint32_t maxDispatchGroupsX = kSceneMaxDispatchGroupsX;
    };

    struct SceneDispatch
    {
        uint32_t groupsX;
        uint32_t tailThreads;
    };

    [[nodiscard]] constexpr SceneDispatch PlanSceneDispatch(uint32_t count)
    {
        constexpr auto groupSize = SceneAbi::kTableGroupSize;
        if (count == 0)
        {
            return {};
        }
        return {1 + (count - 1) / groupSize, 1 + (count - 1) % groupSize};
    }

    [[nodiscard]] constexpr bool MatchesSceneTableGroup(std::array<uint32_t, 3> group)
    {
        return group == std::array{SceneAbi::kTableGroupSize, 1u, 1u};
    }

    struct SceneTableInfo
    {
        std::string_view name;
        uint32_t recordStride;
        uint32_t updateStride;
    };

    [[nodiscard]] const SceneTableInfo& DescribeSceneTable(SceneTable table);

    enum class SceneStorageBoundary
    {
        EmptyTable,
        StorageRange,
        Dispatch,
        StorageAlignment,
        ByteOverflow
    };

    struct SceneStorageError
    {
        SceneTable table;
        SceneStorageBoundary boundary;
        uint64_t requestedEntries;
        uint64_t requestedBytes;
        uint64_t maxEntries;
    };

    struct SceneTableAllocation
    {
        uint32_t capacity;
        uint64_t sizeBytes;
        SceneDispatch clear;
    };

    using SceneTableAllocations = std::array<SceneTableAllocation, kSceneTables.size()>;
    using SceneUpdateCounts = std::array<uint64_t, kSceneTables.size()>;

    [[nodiscard]] std::variant<SceneTableAllocations, SceneStorageError>
    PlanSceneTables(const SceneDesc& desc, const SceneStorageLimits& limits);

    struct SceneScatterBatch
    {
        SceneTable table;
        uint64_t firstUpdate;
        uint32_t count;
        uint64_t offsetBytes;
        uint64_t sizeBytes;
        SceneDispatch dispatch;
    };

    struct SceneScatterPlan
    {
        std::vector<SceneScatterBatch> batches;
        uint64_t bufferBytes = 0;
        uint64_t uploadBytes = 0;
    };

    [[nodiscard]] std::variant<SceneScatterPlan, SceneStorageError>
    PlanSceneScatter(const SceneUpdateCounts& counts, const SceneStorageLimits& limits);

    [[nodiscard]] std::optional<uint64_t> PlanSceneRootSlice(const SceneStorageLimits& limits);
}
