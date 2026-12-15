#pragma once

#include "SceneTablePlan.h"

#include <origo/render/SceneView.h>

namespace origo::render::detail
{
    enum class WorkLayout
    {
        Fixed,
        Comparison,
        Statistics,
        Detailed
    };

    // Optional outputs of a comparison kernel. Neither changes the logical work capacity.
    struct WorkInspectionLayout
    {
        uint32_t listSuffixEntries = 0;
        uint32_t instanceStrideBytes = 0;

        [[nodiscard]] bool Enabled() const { return listSuffixEntries || instanceStrideBytes; }
    };

    struct ConsumptionInspectionLayout
    {
        uint32_t checkSuffixEntries = 0;
        uint32_t loadStrideBytes = 0;
    };

    struct GeometryWorkPlan
    {
        uint32_t instances;
        uint32_t maps;
        uint32_t capacity;
        WorkLayout layout;
        WorkInspectionLayout inspection;
        ConsumptionInspectionLayout consumption;
        uint32_t listEntries = 0;
        uint64_t listCopyBytes = 0;
        uint64_t instanceDataBytes = 0;
        uint64_t fixedBytes = 0;
        uint64_t listBytes = 0;
        uint64_t countsBytes = 0;
        uint64_t bucketBytes = 0;
        uint64_t diagnosticsBytes = 0;
        uint64_t checkBytes = 0;
        uint64_t loadBytes = 0;
        uint64_t observationBytes = 0;

        [[nodiscard]] bool GeneratesFixed() const { return layout != WorkLayout::Statistics; }
        [[nodiscard]] bool GeneratesCompact() const { return layout != WorkLayout::Fixed; }
        [[nodiscard]] bool ConsumesCompact() const { return layout == WorkLayout::Detailed; }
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
    PlanGeometryWork(const SceneDesc& scene, WorkLayout layout, uint32_t capacity,
                     const SceneStorageLimits& limits, uint64_t maxBufferBytes,
                     WorkInspectionLayout inspection = {},
                     ConsumptionInspectionLayout consumption = {});
}
