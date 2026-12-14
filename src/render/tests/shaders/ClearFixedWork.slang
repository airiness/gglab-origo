#include "FixedWorkLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void clearFixedWork(uint3 thread: SV_DispatchThreadID)
{
    if (thread.x >= indices.capacity)
    {
        return;
    }

    let table = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkItem>(indices.table);
    table[thread.x] = (SceneAbi::WorkItem)0;
}
