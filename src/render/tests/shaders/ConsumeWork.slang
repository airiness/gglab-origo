#include "FixedWorkLayout.h"
#include "../../shaders/ConsumeWork.slangh"

#if defined(ORIGO_TRACE_WORK_LOADS)
enum ConsumptionFault
{
    None,
    DirectoryGeneration,
    InvalidAddress,
    DirectoryOverlap,
    PositionRange,
    SectionRange,
    ExtraLoad,
    DuplicateLoad
};

uint TraceLoad(uint index, out SceneAbi::WorkItem item)
{
    item = LoadWorkItem(index);
    let loads = OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::WorkLoad>(indices.loads);
    uint previous;
    InterlockedAdd(loads[index].count, 1, previous);
    // Keep the actual load live even for a repeated read whose check is discarded.
    InterlockedOr(loads[index].instanceSlot, item.instanceSlot);
    InterlockedOr(loads[index].sectionIndex, item.sectionIndex);
    InterlockedOr(loads[index].instanceGeneration, item.instanceGeneration);
    return previous;
}

void ChangeDirectoryInput(ConsumptionFault fault, inout SceneAbi::GeometryAddress address)
{
    if (fault == ConsumptionFault.DirectoryGeneration)
    {
        address.generation = address.generation == 1 ? 2 : 1;
    }
    if (fault == ConsumptionFault.InvalidAddress)
    {
        address.flags &= ~SceneAbi::kAddressValid;
    }
    if (fault == ConsumptionFault.DirectoryOverlap)
    {
        let end = view.scene.geometryCapacity * SceneAbi::kGeometryAddressStrideBytes;
        address.blockBaseBytes = end - SceneAbi::kGeometryBlockAlignmentBytes;
    }
}
#endif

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
#if defined(ORIGO_TRACE_WORK_LOADS)
    let fault = ConsumptionFault(indices.inspectionParameter);
    SceneAbi::WorkItem item;
    let previous = TraceLoad(index, item);
    if (index == 0)
    {
        SceneAbi::WorkItem discarded;
        if (fault == ConsumptionFault.ExtraLoad && effectiveCount < indices.capacity)
        {
            TraceLoad(effectiveCount, discarded);
        }
        // Thread zero's first increment returns zero. Use that runtime value for a distinct load.
        if (fault == ConsumptionFault.DuplicateLoad && previous < effectiveCount)
        {
            TraceLoad(previous, discarded);
        }
    }
#else
    let item = LoadWorkItem(index);
#endif
    let storage = OrigoBindless::ResolveRawBuffer(indices.geometryData);
    WorkQuery query;
    uint status = ReadWorkGeometry(item, storage, query);
    if (status == SceneAbi::kWorkSuccess)
    {
        uint section = item.sectionIndex;
#if defined(ORIGO_TRACE_WORK_LOADS)
        ChangeDirectoryInput(fault, query.geometry.address);
        if (fault == ConsumptionFault.SectionRange)
        {
            section = query.geometry.description.sectionCount;
        }
#endif
        status = ReadWorkTriangle(storage, section, query);
    }
    if (status == SceneAbi::kWorkSuccess)
    {
#if defined(ORIGO_TRACE_WORK_LOADS)
        if (fault == ConsumptionFault.PositionRange)
        {
            // Place the third word at the exclusive end, even for a nonzero first vertex.
            let start = query.geometry.address.blockBytes - 2 * SceneAbi::kGeometryWordBytes;
            let offset = query.check.index0 * SceneAbi::kGeometryVectorStrideBytes;
            query.geometry.address.positionOffsetBytes = start - offset;
        }
#endif
        status = ReadWorkPosition(storage, query);
    }
    query.check.status = status;
    WriteWorkCheck(index, query.check);
}
