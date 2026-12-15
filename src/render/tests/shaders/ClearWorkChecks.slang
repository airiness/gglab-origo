#include "FixedWorkLayout.h"
#include "../../shaders/ClearWork.slangh"

#if defined(ORIGO_TRACE_WORK_LOADS)
[[vk::push_constant]]
ConstantBuffer<SceneTestAbi::ClearLoads> trace : register(b1, space1);
#else
[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearWorkChecksIndices> indices : register(b1, space1);
#endif

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void clearWorkChecks(uint3 thread: SV_DispatchThreadID)
{
#if defined(ORIGO_TRACE_WORK_LOADS)
    let indices = trace.base;
#endif
    if (!ClearWorkElement(thread.x, indices.capacity, indices.checks, (SceneAbi::WorkCheck)0))
    {
        return;
    }
#if defined(ORIGO_TRACE_WORK_LOADS)
    let loads = OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::WorkLoad>(trace.loads);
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
