#include "FixedWorkLayout.h"
#include "../../shaders/ConsumeWork.slangh"

#if defined(ORIGO_TRACE_WORK_LOADS)
[[vk::push_constant]]
ConstantBuffer<SceneTestAbi::TraceConsumption> trace : register(b1, space1);
#else
[[vk::push_constant]]
ConstantBuffer<SceneAbi::ConsumeWorkIndices> bindings : register(b1, space1);
#endif

#if defined(ORIGO_TRACE_WORK_LOADS)
uint RecordLoad(uint index, SceneAbi::WorkItem item)
{
    let loads = OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::WorkLoad>(trace.loads);
    uint previous;
    InterlockedAdd(loads[index].count, 1, previous);
    // Keep the actual load live even for a repeated read whose check is discarded.
    InterlockedOr(loads[index].instanceSlot, item.instanceSlot);
    InterlockedOr(loads[index].sectionIndex, item.sectionIndex);
    InterlockedOr(loads[index].instanceGeneration, item.instanceGeneration);
    return previous;
}

// Only the two intentional negative controls can read outside the ordinary loader.
void InjectLoad(SceneAbi::ConsumeWorkIndices indices, uint index)
{
    let item =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkItem>(indices.items)[index];
    RecordLoad(index, item);
}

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
[numthreads(SceneAbi::kWorkGroupSize, 1, 1)]
void consumeWork(uint3 thread: SV_DispatchThreadID)
{
#if defined(ORIGO_TRACE_WORK_LOADS)
    let indices = trace.base;
#else
    SceneAbi::ConsumeWorkIndices indices = bindings;
#endif
    let index = thread.x;
    uint effectiveCount;
    SceneAbi::WorkItem item;
    if (!TryLoadWorkItem(indices, index, effectiveCount, item))
    {
#if defined(ORIGO_TRACE_WORK_LOADS)
        if (trace.fault == SceneTestAbi::kFaultExtraLoad && index == effectiveCount &&
            index < indices.capacity)
        {
            InjectLoad(indices, index);
        }
#endif
        return;
    }
#if defined(ORIGO_TRACE_WORK_LOADS)
    let previous = RecordLoad(index, item);
    let fault = trace.fault;
    // Thread zero's first increment returns zero. Use that runtime value for a distinct load.
    if (fault == SceneTestAbi::kFaultDuplicateLoad && index == 0 && previous < effectiveCount)
    {
        InjectLoad(indices, previous);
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
