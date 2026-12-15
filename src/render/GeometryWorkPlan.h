#pragma once

#include "SceneTablePlan.h"

#include <origo/render/SceneView.h>

namespace origo::render::detail
{
    // Storage layouts only. Session submissions use Fixed or Comparison.
    enum class WorkLayout
    {
        Fixed,
        Comparison,
        Statistics,
        Detailed
    };

    struct GeometryWorkPlan
    {
        uint32_t instances;
        uint32_t maps;
        uint32_t capacity;
        bool append = false;
        bool guard = false;
        uint32_t listEntries = 0;
        uint64_t listCopyBytes = 0;
        uint64_t reservationBytes = 0;
        uint64_t fixedBytes = 0;
        uint64_t listBytes = 0;
        uint64_t countsBytes = 0;
        uint64_t bucketBytes = 0;
        uint64_t diagnosticsBytes = 0;
        uint64_t checkBytes = 0;
        uint64_t observationBytes = 0;
    };

    [[nodiscard]] std::variant<GeometryWorkPlan, GeometryWorkError>
    PlanGeometryWork(const SceneDesc& scene, WorkLayout layout, uint32_t capacity,
                     const SceneStorageLimits& limits, uint64_t maxBufferBytes,
                     bool recordReservations = false, bool guard = false);
}
