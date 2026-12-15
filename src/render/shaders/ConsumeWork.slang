#include "ConsumeWork.slangh"

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void consumeWork(uint3 thread: SV_DispatchThreadID)
{
    let index = thread.x;
    uint effectiveCount;
    if (!InWorkPrefix(index, effectiveCount))
    {
        return;
    }
    let item = LoadWorkItem(index);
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
    WriteWorkCheck(index, query.check);
}
