#include "ConsumeWork.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ConsumeWorkIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kWorkGroupSize, 1, 1)]
void consumeWork(uint3 thread: SV_DispatchThreadID)
{
    let index = thread.x;
    uint effectiveCount;
    SceneAbi::WorkItem item;
    if (!TryLoadWorkItem(indices, index, effectiveCount, item))
    {
        return;
    }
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
