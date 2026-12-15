#include "FixedWorkLayout.h"
#include "../../shaders/ConsumeWork.slangh"

// Both variants resolve the list only here. Account for the exact index at the load site.
uint LoadWorkItem(uint index, out SceneAbi::WorkItem item)
{
    item = OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkItem>(indices.items)[index];
#if defined(ORIGO_TRACE_WORK_LOADS)
    let loads =
        OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::WorkLoad>(indices.itemData);
    uint previous;
    InterlockedAdd(loads[index].count, 1, previous);
    // Keep the actual load live even for a repeated read whose check is discarded.
    InterlockedOr(loads[index].instanceSlot, item.instanceSlot);
    InterlockedOr(loads[index].sectionIndex, item.sectionIndex);
    InterlockedOr(loads[index].instanceGeneration, item.instanceGeneration);
    return previous;
#else
    return 0;
#endif
}

#if defined(ORIGO_TRACE_WORK_LOADS)
void ChangeDirectoryInput(uint fault, inout SceneAbi::GeometryAddress address)
{
    if (fault == SceneTestAbi::kFaultDirectoryGeneration)
    {
        address.generation = address.generation == 1 ? 2 : 1;
    }
    if (fault == SceneTestAbi::kFaultInvalidAddress)
    {
        address.flags &= ~SceneAbi::kAddressValid;
    }
    if (fault == SceneTestAbi::kFaultDirectoryOverlap)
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
    SceneAbi::WorkItem item;
    let previous = LoadWorkItem(index, item);
#if defined(ORIGO_TRACE_WORK_LOADS)
    let fault = indices.inspectionParameter;
    if (index == 0)
    {
        SceneAbi::WorkItem discarded;
        if (fault == SceneTestAbi::kFaultExtraLoad && effectiveCount < indices.capacity)
        {
            LoadWorkItem(effectiveCount, discarded);
        }
        // Thread zero's first increment returns zero. Use that runtime value for a distinct load.
        if (fault == SceneTestAbi::kFaultDuplicateLoad && previous < effectiveCount)
        {
            LoadWorkItem(previous, discarded);
        }
    }
#endif
    let storage = OrigoBindless::ResolveRawBuffer(indices.geometryData);
    WorkQuery query;
    uint status = ReadWorkGeometry(item, storage, query);
    if (status == SceneAbi::kWorkSuccess)
    {
        uint section = item.sectionIndex;
#if defined(ORIGO_TRACE_WORK_LOADS)
        ChangeDirectoryInput(fault, query.directory.address);
        if (fault == SceneTestAbi::kFaultSectionRange)
        {
            section = query.directory.description.sectionCount;
        }
#endif
        status = ReadWorkTriangle(storage, section, query);
    }
    if (status == SceneAbi::kWorkSuccess)
    {
#if defined(ORIGO_TRACE_WORK_LOADS)
        if (fault == SceneTestAbi::kFaultPositionRange)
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
