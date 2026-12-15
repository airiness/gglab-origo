#include "FixedWorkLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearWorkChecksIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void clearWorkChecks(uint3 thread: SV_DispatchThreadID)
{
    if (thread.x >= indices.capacity)
    {
        return;
    }
    let checks = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkCheck>(indices.checks);
    checks[thread.x] = (SceneAbi::WorkCheck)0;
#if defined(ORIGO_TRACE_WORK_LOADS)
    let loads =
        OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::WorkLoad>(indices.itemData);
    loads[thread.x] = (SceneTestAbi::WorkLoad)0;
    if (thread.x == 0)
    {
        SceneAbi::WorkCheck guard = (SceneAbi::WorkCheck)0;
        guard.status = SceneTestAbi::kGuardSlot;
        checks[indices.capacity] = guard;
    }
#endif
}
