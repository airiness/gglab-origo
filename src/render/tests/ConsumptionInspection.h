#pragma once

#include "WorkConsumption.h"

#include <origo/render/test/FixedWorkFixture.h>

namespace origo::render::test
{
    [[nodiscard]] detail::ConsumptionInspectionLayout
    ConsumptionLayout(const CompactOptions& options);
    [[nodiscard]] GeometryWorkData& DeliveredWork(const rhi::Queue& queue,
                                                  const FixedWorkSubmission& request,
                                                  GeometryWorkResult& result);
    void CheckConsumptionEvidence(const FixedWorkSubmission& request, ObservedWork& observation);
}
