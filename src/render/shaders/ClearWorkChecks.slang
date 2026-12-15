#include "ClearWork.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearWorkChecksIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void clearWorkChecks(uint3 thread: SV_DispatchThreadID)
{
    ClearWorkElement(thread.x, indices.capacity, indices.checks, (SceneAbi::WorkCheck)0);
}
