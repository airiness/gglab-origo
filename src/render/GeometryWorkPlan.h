#pragma once

#include "SceneTablePlan.h"

#include <origo/render/GeometryWorkTypes.h>

namespace origo::render::detail
{
    [[nodiscard]] constexpr SceneDispatch PlanWorkDispatch(uint32_t count)
    {
        return PlanSceneDispatch(count, SceneAbi::kWorkGroupSize);
    }

    // Execution is fixed before observation admission. BudgetFull never removes a stage.
    struct WorkStages
    {
        bool fixed = false;
        bool compact = false;
        bool consume = false;
    };

    // Optional outputs of comparison kernels leave the logical work capacity unchanged.
    struct WorkInspectionLayout
    {
        uint32_t listSuffixEntries = 0;
        uint32_t instanceStrideBytes = 0;
        uint32_t itemStrideBytes = 0;
        uint32_t checkSuffixEntries = 0;
        bool rawChecks = false;

        [[nodiscard]] bool Enabled() const
        {
            return listSuffixEntries || instanceStrideBytes || itemStrideBytes ||
                   checkSuffixEntries || rawChecks;
        }
    };

    struct GeometryWorkPlan
    {
        uint32_t instances;
        uint32_t maps;
        uint32_t capacity;
        WorkStages stages;
        WorkInspectionLayout inspection;
        GeometryWorkRequest request;
        uint32_t geometries;
        uint32_t materials;
        bool clearList = true;
        uint32_t listEntries = 0;
        uint64_t fixedCopyBytes = 0;
        uint64_t listCopyBytes = 0;
        uint64_t checkCopyBytes = 0;
        uint64_t instanceDataBytes = 0;
        uint64_t fixedBytes = 0;
        uint64_t listBytes = 0;
        uint64_t countsBytes = 0;
        uint64_t bucketBytes = 0;
        uint64_t diagnosticsBytes = 0;
        uint64_t checkBytes = 0;
        uint64_t itemDataBytes = 0;
        uint64_t observationBytes = 0;
        bool mesh = false;

        [[nodiscard]] bool ReturnsDetails() const
        {
            return request.inspection == GeometryWorkInspection::Detailed;
        }
        [[nodiscard]] bool ReturnsList() const { return stages.compact && ReturnsDetails(); }
        [[nodiscard]] bool CopiesList() const
        {
            return ReturnsList() && (capacity || inspection.listSuffixEntries);
        }
    };

    [[nodiscard]] std::variant<GeometryWorkPlan, GeometryWorkError>
    PlanGeometryWork(const SceneDesc& scene, WorkStages stages, GeometryWorkRequest request,
                     const SceneStorageLimits& limits, uint64_t maxBufferBytes,
                     WorkInspectionLayout inspection = {}, bool clearList = true);
}
