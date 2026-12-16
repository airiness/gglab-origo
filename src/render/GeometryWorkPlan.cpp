#include "GeometryWorkPlan.h"

#include <origo/core/CheckedArithmetic.h>
#include <origo/render/RenderScene.h>
#include <origo/rhi/Bindless.h>

#include <algorithm>
#include <limits>

namespace origo::render::detail
{
    std::variant<GeometryWorkPlan, GeometryWorkError>
    PlanGeometryWork(const SceneDesc& scene, WorkStages stages, GeometryWorkRequest request,
                     const SceneStorageLimits& limits, uint64_t maxBufferBytes,
                     WorkInspectionLayout inspection, bool clearList)
    {
        if ((!stages.fixed && !stages.compact) || (stages.consume && !stages.compact))
        {
            return GeometryWorkError{"geometryWork", "stages", 0, 1};
        }
        const auto capacity = request.capacity.value_or(scene.materialMapCapacity);
        GeometryWorkPlan plan{scene.instanceCapacity,
                              scene.materialMapCapacity,
                              capacity,
                              stages,
                              inspection,
                              request,
                              scene.geometryCapacity,
                              scene.materialCapacity,
                              clearList};
        const bool append = stages.compact;
        if (plan.ReturnsDetails() ? !stages.fixed : !append)
        {
            return GeometryWorkError{
                "geometryWork", "inspection", static_cast<uint32_t>(request.inspection),
                static_cast<uint32_t>(stages.fixed ? GeometryWorkInspection::Detailed
                                                   : GeometryWorkInspection::Statistics)};
        }
        if (!append)
        {
            plan.capacity = 0;
        }
        if (!plan.maps)
        {
            return GeometryWorkError{"material maps", "minimum capacity", 0, 1};
        }
        if (append && capacity > plan.maps)
        {
            return GeometryWorkError{"list", "capacity", capacity, plan.maps};
        }
        if (!plan.ReturnsList() && inspection.Enabled())
        {
            return GeometryWorkError{"comparison", "instrumentation", 1, 0};
        }
        if (!stages.consume &&
            (inspection.itemStrideBytes || inspection.checkSuffixEntries || inspection.rawChecks))
        {
            return GeometryWorkError{"itemData", "instrumentation", 1, 0};
        }
        // Zero capacity still needs a defined view. Copy only explicitly requested entries.
        const uint64_t entries = uint64_t{plan.capacity} + inspection.listSuffixEntries;
        if (entries > std::numeric_limits<uint32_t>::max())
        {
            return GeometryWorkError{"list", "entries", entries,
                                     std::numeric_limits<uint32_t>::max()};
        }
        const bool copyList = plan.CopiesList();
        plan.listEntries = append ? std::max(1u, static_cast<uint32_t>(entries)) : 0;
        const auto maxGroups = std::min(limits.maxDispatchGroupsX, kSceneMaxDispatchGroupsX);
        const auto groups = PlanWorkDispatch(plan.instances).groupsX;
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
            uint32_t suffix = 0;
        };
        // Auxiliary output belongs to the selected kernel, outside the logical dispatch.
        const uint32_t checkSuffix = inspection.checkSuffixEntries;
        const uint64_t checks = stages.consume && capacity ? uint64_t{capacity} + checkSuffix : 0;
        if (checks > std::numeric_limits<uint32_t>::max())
        {
            return GeometryWorkError{"checks", "entries", checks,
                                     std::numeric_limits<uint32_t>::max()};
        }
        const std::array buffers{
            Buffer{"fixed", stages.fixed ? plan.maps : 0, sizeof(SceneAbi::WorkItem),
                   plan.fixedBytes, plan.ReturnsDetails()},
            Buffer{"list", plan.listEntries, sizeof(SceneAbi::WorkItem), plan.listBytes, copyList},
            Buffer{"instanceData", inspection.instanceStrideBytes ? plan.instances : 0,
                   inspection.instanceStrideBytes, plan.instanceDataBytes, true},
            Buffer{"counts", append, sizeof(SceneAbi::WorkCounts), plan.countsBytes, true},
            Buffer{"bucket", append, sizeof(SceneAbi::WorkBucket), plan.bucketBytes, true},
            Buffer{"diagnostics", append, sizeof(SceneAbi::WorkDiagnostics), plan.diagnosticsBytes,
                   true},
            Buffer{"checks", static_cast<uint32_t>(checks), sizeof(SceneAbi::WorkCheck),
                   plan.checkBytes, plan.ReturnsDetails(), checkSuffix},
            Buffer{"itemData", inspection.itemStrideBytes ? capacity : 0,
                   inspection.itemStrideBytes, plan.itemDataBytes, true}};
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
            const auto dispatch = PlanWorkDispatch(buffer.entries - buffer.suffix);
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
        plan.fixedCopyBytes = plan.ReturnsDetails() ? plan.fixedBytes : 0;
        plan.listCopyBytes = copyList ? plan.listBytes : 0;
        plan.checkCopyBytes = plan.ReturnsDetails() ? plan.checkBytes : 0;
        return plan;
    }
}
