#include "FixedWorkLayout.h"
#include "../../shaders/ClearWork.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearWorkChecksIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void clearWorkChecks(uint3 thread: SV_DispatchThreadID)
{
    if (!ClearWorkElement(thread.x, indices.capacity, indices.checks, (SceneAbi::WorkCheck)0))
    {
        return;
    }
#if defined(ORIGO_TRACE_WORK_LOADS)
    let loads =
        OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::WorkLoad>(indices.itemData);
    loads[thread.x] = (SceneTestAbi::WorkLoad)0;
    if (thread.x == 0)
    {
        let checks =
            OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkCheck>(indices.checks);
        SceneAbi::WorkCheck guard = (SceneAbi::WorkCheck)0;
        guard.status = SceneTestAbi::kGuardSlot;
        checks[indices.capacity] = guard;
    }
#endif
}
