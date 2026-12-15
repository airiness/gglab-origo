#include "FixedWorkLayout.h"
#include "../../shaders/ConsumeWork.slangh"

#if defined(ORIGO_TRACE_WORK_LOADS)
[[vk::push_constant]]
ConstantBuffer<SceneTestAbi::TraceConsumption> trace : register(b1, space1);
#else
[[vk::push_constant]]
ConstantBuffer<SceneAbi::ConsumeWorkIndices> bindings : register(b1, space1);
#endif

uint LoadTestItem(SceneAbi::ConsumeWorkIndices indices, uint index, out SceneAbi::WorkItem item)
{
    item = LoadWorkItem(indices, index);
#if defined(ORIGO_TRACE_WORK_LOADS)
    let loads = OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::WorkLoad>(trace.loads);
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
#if defined(ORIGO_TRACE_WORK_LOADS)
    let indices = trace.base;
#else
    SceneAbi::ConsumeWorkIndices indices = bindings;
#endif
    let index = thread.x;
    uint effectiveCount;
    if (!InWorkPrefix(indices, index, effectiveCount))
    {
        return;
    }
    SceneAbi::WorkItem item;
    let previous = LoadTestItem(indices, index, item);
#if defined(ORIGO_TRACE_WORK_LOADS)
    let fault = trace.fault;
    if (index == 0)
    {
        SceneAbi::WorkItem discarded;
        if (fault == SceneTestAbi::kFaultExtraLoad && effectiveCount < indices.capacity)
        {
            LoadTestItem(indices, effectiveCount, discarded);
        }
        // Thread zero's first increment returns zero. Use that runtime value for a distinct load.
        if (fault == SceneTestAbi::kFaultDuplicateLoad && previous < effectiveCount)
        {
            LoadTestItem(indices, previous, discarded);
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
    WriteWorkCheck(indices, index, query.check);
}
