#include "SceneTable.slangh"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void clearSceneTable(uint3 thread : SV_DispatchThreadID)
{
    if (thread.x >= indices.capacity)
    {
        return;
    }

    let table = OrigoBindless::ResolveStructuredUavUniform<TableRecord>(indices.table);
    table[thread.x] = (TableRecord)0;
}
