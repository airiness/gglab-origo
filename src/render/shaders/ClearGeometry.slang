#include "SceneLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kGeometryClearGroupSize, 1, 1)]
void clearGeometry(uint3 thread: SV_DispatchThreadID)
{
    if (thread.x >= indices.capacity)
    {
        return;
    }

    let table =
        OrigoBindless::ResolveStructuredUavUniform<SceneAbi::GeometryClearRecord>(indices.table);
    table[thread.x] = (SceneAbi::GeometryClearRecord)0;
}
