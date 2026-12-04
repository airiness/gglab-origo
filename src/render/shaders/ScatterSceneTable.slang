#include "SceneTable.slangh"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ScatterIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void scatterSceneTable(uint3 thread : SV_DispatchThreadID)
{
    if (thread.x >= indices.count)
    {
        return;
    }

    let input = OrigoBindless::ResolveStructuredBufferUniform<TableUpdate>(indices.input);
    let table = OrigoBindless::ResolveStructuredUavUniform<TableRecord>(indices.table);
    let update = input[thread.x];
    table[update.slot] = update.record;
}
