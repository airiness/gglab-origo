#pragma once

#include <origo/render/test/FixedWorkFixture.h>

namespace origo::render::test
{
    void CheckStatisticsMutations(SceneViewReceipt frame, uint32_t capacity);
    void CheckConsumptionMutations(FixedWorkSubmission frame);
    void CheckDetailedMutations(SceneViewReceipt frame, uint32_t maps, uint32_t capacity);
    void CheckLateTableVisibility(SceneViewReceipt frame, uint32_t maps);
}
