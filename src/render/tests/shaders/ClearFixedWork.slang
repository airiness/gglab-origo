#include "FixedWorkLayout.h"
#include "../../shaders/ClearWork.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void clearFixedWork(uint3 thread: SV_DispatchThreadID)
{
    ClearWorkElement(thread.x, indices.capacity, indices.table, (SceneAbi::WorkItem)0);
}
