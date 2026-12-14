#include "GeometryWorkPlan.h"

#include <origo/core/CheckedArithmetic.h>
#include <origo/render/RenderScene.h>
#include <origo/rhi/Bindless.h>

#include <algorithm>
#include <limits>

namespace origo::render::detail
{
    std::variant<GeometryWorkPlan, GeometryWorkError>
    PlanGeometryWork(const SceneDesc& scene, WorkLayout layout, uint32_t capacity,
                     const SceneStorageLimits& limits, uint64_t maxBufferBytes)
    {
        const bool append = layout != WorkLayout::Fixed;
        const bool fixed = layout != WorkLayout::Statistics;
        const bool detailed = layout == WorkLayout::Detailed;
        GeometryWorkPlan plan{scene.instanceCapacity, scene.materialMapCapacity,
                              append ? capacity : 0};
        if (!plan.maps)
        {
            return GeometryWorkError{"material maps", "minimum capacity", 0, 1};
        }
        if (append && (!capacity || capacity > plan.maps ||
                       (layout == WorkLayout::Comparison && capacity != plan.maps)))
        {
            return GeometryWorkError{"list", "capacity", capacity, plan.maps};
        }
        const auto maxGroups = std::min(limits.maxDispatchGroupsX, kSceneMaxDispatchGroupsX);
        const auto groups = PlanSceneDispatch(plan.instances).groupsX;
        if (!groups)
        {
            return GeometryWorkError{"generation", "minimum groupsX", 0, 1};
        }
        if (groups > maxGroups)
        {
            return GeometryWorkError{"generation", "groupsX", groups, maxGroups};
        }

        // One whole buffer per view. Offset zero is aligned to every nonzero device
        // alignment and stride; only the range, not its padded allocation, is copied.
        struct Buffer
        {
            std::string_view name;
            uint32_t entries;
            uint32_t stride;
            uint64_t& bytes;
            bool copy;
        };
        constexpr uint32_t kCheckStride = 6 * 16;
        const std::array buffers{
            Buffer{"fixed", fixed ? plan.maps : 0, sizeof(SceneAbi::WorkItem), plan.fixedBytes,
                   true},
            Buffer{"list", plan.capacity, sizeof(SceneAbi::WorkItem), plan.listBytes, fixed},
            Buffer{"counts", append, sizeof(SceneAbi::WorkCounts), plan.countsBytes, true},
            Buffer{"bucket", append, sizeof(SceneAbi::WorkBucket), plan.bucketBytes, true},
            Buffer{"diagnostics", append, sizeof(SceneAbi::WorkDiagnostics), plan.diagnosticsBytes,
                   true},
            Buffer{"checks", detailed ? capacity : 0, kCheckStride, plan.checkBytes, true}};
        for (const auto& buffer : buffers)
        {
            if (!buffer.entries)
            {
                continue;
            }
            const auto stride = buffer.stride;
            if (!limits.storageOffsetAlignmentBytes)
            {
                return GeometryWorkError{buffer.name, "storageOffsetAlignmentBytes", 0, 1};
            }
            constexpr auto kMaxWorkStride = rhi::BindlessInfo::kMaxStructuredViewStrideBytes;
            if (stride < sizeof(uint32_t) || stride % sizeof(uint32_t) || stride > kMaxWorkStride)
            {
                return GeometryWorkError{buffer.name, "structuredStrideBytes", stride,
                                         kMaxWorkStride};
            }
            const auto size = core::TryMultiply(buffer.entries, stride);
            if (!size || *size > maxBufferBytes)
            {
                return GeometryWorkError{buffer.name, "maxBufferBytes",
                                         size.value_or(std::numeric_limits<uint64_t>::max()),
                                         maxBufferBytes};
            }
            if (*size > limits.maxStorageRangeBytes)
            {
                return GeometryWorkError{buffer.name, "maxStorageRangeBytes", *size,
                                         limits.maxStorageRangeBytes};
            }
            const auto dispatch = PlanSceneDispatch(buffer.entries);
            if (dispatch.groupsX > maxGroups)
            {
                return GeometryWorkError{buffer.name, "groupsX", dispatch.groupsX, maxGroups};
            }
            buffer.bytes = *size;
            if (buffer.copy)
            {
                const auto total = core::TryAdd(plan.observationBytes, *size);
                if (!total)
                {
                    return GeometryWorkError{buffer.name, "copyBytes", *size,
                                             std::numeric_limits<uint64_t>::max() -
                                                 plan.observationBytes};
                }
                plan.observationBytes = *total;
            }
        }
        return plan;
    }
}
