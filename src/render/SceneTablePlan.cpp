#include "SceneTablePlan.h"

#include <origo/core/CheckedArithmetic.h>
#include <origo/render/RenderScene.h>

#include <algorithm>
#include <limits>
#include <numeric>

namespace origo::render::detail
{
    namespace
    {
        constexpr auto kMaxBytes = std::numeric_limits<uint64_t>::max();

        constexpr std::array<SceneTableInfo, kSceneTables.size()> kTableInfo{{
            {"instances", sizeof(SceneAbi::InstanceRecord), sizeof(SceneAbi::InstanceUpdate)},
            {"geometries", sizeof(SceneAbi::GeometryRecord), sizeof(SceneAbi::GeometryUpdate)},
            {"materials", sizeof(SceneAbi::MaterialRecord), sizeof(SceneAbi::MaterialUpdate)},
            {"material maps", sizeof(SceneAbi::MaterialMapRecord),
             sizeof(SceneAbi::MaterialMapUpdate)},
        }};

        uint64_t MaxDispatchEntries(const SceneStorageLimits& limits)
        {
            return uint64_t{std::min(limits.maxDispatchGroupsX, kSceneMaxDispatchGroupsX)} *
                   SceneAbi::kTableGroupSize;
        }

        std::optional<uint64_t> AlignUp(uint64_t value, uint64_t alignment)
        {
            const auto remainder = value % alignment;
            const auto padding = remainder == 0 ? 0 : alignment - remainder;
            return core::TryAdd(value, padding);
        }
    }

    const SceneTableInfo& DescribeSceneTable(SceneTable table)
    {
        return kTableInfo[static_cast<std::size_t>(table)];
    }

    std::variant<SceneTableAllocations, SceneStorageError>
    PlanSceneTables(const SceneDesc& desc, const SceneStorageLimits& limits)
    {
        const std::array capacities{desc.instanceCapacity, desc.geometryCapacity,
                                    desc.materialCapacity, desc.materialMapCapacity};
        SceneTableAllocations allocations{};
        for (std::size_t i = 0; i < kSceneTables.size(); ++i)
        {
            const auto table = kSceneTables[i];
            const auto stride = DescribeSceneTable(table).recordStride;
            const auto count = capacities[i];
            const auto bytes = uint64_t{count} * stride;
            const auto storageEntries = limits.maxStorageRangeBytes / stride;
            const auto dispatchEntries = MaxDispatchEntries(limits);
            const auto maxEntries = std::min(storageEntries, dispatchEntries);
            if (count == 0 || count > maxEntries)
            {
                auto boundary = SceneStorageBoundary::EmptyTable;
                if (count != 0)
                {
                    boundary = storageEntries <= dispatchEntries
                                   ? SceneStorageBoundary::StorageRange
                                   : SceneStorageBoundary::Dispatch;
                }
                return SceneStorageError{table, boundary, count, bytes, maxEntries};
            }
            allocations[i] = {count, bytes, PlanSceneDispatch(count)};
        }
        return allocations;
    }

    std::variant<SceneScatterPlan, SceneStorageError>
    PlanSceneScatter(const SceneUpdateCounts& counts, const SceneStorageLimits& limits)
    {
        SceneScatterPlan plan;
        for (std::size_t i = 0; i < kSceneTables.size(); ++i)
        {
            const auto count = counts[i];
            if (count == 0)
            {
                continue;
            }
            const auto table = kSceneTables[i];
            const auto stride = uint64_t{DescribeSceneTable(table).updateStride};
            const auto storageEntries = limits.maxStorageRangeBytes / stride;
            const auto dispatchEntries = MaxDispatchEntries(limits);
            const auto maxEntries = std::min(storageEntries, dispatchEntries);
            const auto uploadBytes = core::TryMultiply(count, stride);
            if (!uploadBytes)
            {
                return SceneStorageError{table, SceneStorageBoundary::ByteOverflow, count,
                                         kMaxBytes, maxEntries};
            }
            if (maxEntries == 0)
            {
                const auto boundary = storageEntries == 0 ? SceneStorageBoundary::StorageRange
                                                          : SceneStorageBoundary::Dispatch;
                return SceneStorageError{table, boundary, count, *uploadBytes, maxEntries};
            }
            if (limits.storageOffsetAlignmentBytes == 0)
            {
                return SceneStorageError{table, SceneStorageBoundary::StorageAlignment, count,
                                         *uploadBytes, maxEntries};
            }
            const auto factor = limits.storageOffsetAlignmentBytes /
                                std::gcd(limits.storageOffsetAlignmentBytes, stride);
            const auto alignment = core::TryMultiply(factor, stride);
            const auto totalUploadBytes = core::TryAdd(plan.uploadBytes, *uploadBytes);
            if (!alignment || !totalUploadBytes)
            {
                return SceneStorageError{table, SceneStorageBoundary::ByteOverflow, count,
                                         *uploadBytes, maxEntries};
            }
            plan.uploadBytes = *totalUploadBytes;
            for (uint64_t first = 0; first < count;)
            {
                const auto batchCount = static_cast<uint32_t>(std::min(maxEntries, count - first));
                const auto bytes = batchCount * stride;
                const auto offset = AlignUp(plan.bufferBytes, *alignment);
                const auto end = offset ? core::TryAdd(*offset, bytes) : std::nullopt;
                if (!end)
                {
                    return SceneStorageError{table, SceneStorageBoundary::ByteOverflow, count,
                                             *uploadBytes, maxEntries};
                }
                plan.batches.push_back(
                    {table, first, batchCount, *offset, bytes, PlanSceneDispatch(batchCount)});
                plan.bufferBytes = *end;
                first += batchCount;
            }
        }
        return plan;
    }

    std::optional<uint64_t> PlanSceneRootSlice(const SceneStorageLimits& limits)
    {
        if (limits.constantOffsetAlignmentBytes == 0)
        {
            return {};
        }
        const auto bytes =
            AlignUp(sizeof(SceneAbi::SceneRoot), limits.constantOffsetAlignmentBytes);
        if (!bytes || *bytes > limits.maxConstantRangeBytes)
        {
            return {};
        }
        return bytes;
    }
}
