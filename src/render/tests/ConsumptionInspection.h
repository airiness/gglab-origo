#pragma once

#include <origo/render/test/FixedWorkFixture.h>

namespace origo::render::test
{
    [[nodiscard]] uint32_t EncodeFault(ConsumptionFault fault);
    [[nodiscard]] GeometryWorkDetails DeliveredWork(const FixedWorkSubmission& request,
                                                    GeometryWorkResult& result);
    void CheckConsumptionEvidence(const FixedWorkSubmission& request, ObservedWork& observation);
}
