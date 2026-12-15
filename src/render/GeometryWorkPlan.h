#pragma once

#include "SceneTablePlan.h"

#include <origo/render/GeometryWorkTypes.h>

namespace origo::render::detail
{
    enum class WorkLayout
    {
        Fixed,
        Comparison,
        Statistics,
        Detailed,
        InspectedConsumption
    };

    // Optional outputs of comparison kernels leave the logical work capacity unchanged.
    struct WorkInspectionLayout
    {
        uint32_t listSuffixEntries = 0;
        uint32_t instanceStrideBytes = 0;
        uint32_t itemStrideBytes = 0;
        uint32_t checkSuffixEntries = 0;

        [[nodiscard]] bool Enabled() const
        {
            return listSuffixEntries || instanceStrideBytes || itemStrideBytes ||
                   checkSuffixEntries;
        }
    };

    struct GeometryWorkPlan
    {
        uint32_t instances;
        uint32_t maps;
        uint32_t capacity;
        WorkLayout layout;
        WorkInspectionLayout inspection;
        GeometryWorkRequest request;
        uint32_t listEntries = 0;
        uint64_t listCopyBytes = 0;
        uint64_t instanceDataBytes = 0;
        uint64_t fixedBytes = 0;
        uint64_t listBytes = 0;
        uint64_t countsBytes = 0;
        uint64_t bucketBytes = 0;
        uint64_t diagnosticsBytes = 0;
        uint64_t checkBytes = 0;
        uint64_t itemDataBytes = 0;
        uint64_t observationBytes = 0;

        [[nodiscard]] bool GeneratesFixed() const { return layout != WorkLayout::Statistics; }
        [[nodiscard]] bool GeneratesCompact() const { return layout != WorkLayout::Fixed; }
        [[nodiscard]] bool ConsumesCompact() const
        {
            return layout == WorkLayout::Detailed || layout == WorkLayout::InspectedConsumption;
        }
        [[nodiscard]] bool HasInspection() const
        {
            return layout == WorkLayout::InspectedConsumption || inspection.Enabled();
        }
        [[nodiscard]] bool ReturnsList() const
        {
            return layout == WorkLayout::Comparison || ConsumesCompact();
        }
        [[nodiscard]] bool CopiesList() const
        {
            return ReturnsList() && (capacity || inspection.listSuffixEntries);
        }
    };

    [[nodiscard]] std::variant<GeometryWorkPlan, GeometryWorkError>
    PlanGeometryWork(const SceneDesc& scene, WorkLayout layout, GeometryWorkRequest request,
                     const SceneStorageLimits& limits, uint64_t maxBufferBytes,
                     WorkInspectionLayout inspection = {});
}
