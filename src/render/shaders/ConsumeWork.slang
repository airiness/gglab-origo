#include "ConsumeWork.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ConsumeWorkIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void consumeWork(uint3 thread: SV_DispatchThreadID)
{
    let index = thread.x;
    uint effectiveCount;
    if (!InWorkPrefix(indices, index, effectiveCount))
    {
        return;
    }
    let item = LoadWorkItem(indices, index);
    let storage = OrigoBindless::ResolveRawBuffer(indices.geometryData);
    WorkQuery query;
    uint status = ReadWorkGeometry(item, storage, query);
    if (status == SceneAbi::kWorkSuccess)
    {
        status = ReadWorkTriangle(storage, item.sectionIndex, query);
    }
    if (status == SceneAbi::kWorkSuccess)
    {
        status = ReadWorkPosition(storage, query);
    }
    query.check.status = status;
    WriteWorkCheck(indices, index, query.check);
}
