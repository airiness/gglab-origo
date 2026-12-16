#pragma once

#include "GeometryWorkPlan.h"

#include <span>

namespace origo::render::detail
{
    // The caller has already matched the diagnostic sequence to the publication.
    [[nodiscard]] std::optional<GeometryWorkError>
    DecodeStatistics(const GeometryWorkPlan& plan, const SceneAbi::WorkDiagnostics& diagnostics,
                     const SceneAbi::WorkCounts& counts, const SceneAbi::WorkBucket& bucket,
                     GeometryWorkStatistics& result);

    [[nodiscard]] std::optional<GeometryWorkError> DecodeChecks(const GeometryWorkPlan& plan,
                                                                std::span<const std::byte> bytes,
                                                                GeometryWorkDetails& data);
}
