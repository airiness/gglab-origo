#include "FixedWorkLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearCompactIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void clearCompactWork(uint3 thread: SV_DispatchThreadID)
{
#if !defined(ORIGO_PRESERVE_LIST)
    if (thread.x < indices.capacity)
    {
        let items = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkItem>(indices.items);
        SceneAbi::WorkItem item = (SceneAbi::WorkItem)0;
        if (indices.guard != 0 && thread.x == indices.capacity - 1)
        {
            item.instanceSlot = 0x13579bdf;
            item.sectionIndex = 0x2468ace0;
            item.instanceGeneration = 0x76543210;
            item.geometryGeneration = 0x11223344;
        }
        items[thread.x] = item;
    }
#endif
#if defined(ORIGO_RECORD_RESERVATIONS)
    if (thread.x < indices.instanceCapacity)
    {
        let records = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkReservation>(
            indices.reservations);
        records[thread.x] = (SceneAbi::WorkReservation)0;
    }
#endif
    if (thread.x == 0)
    {
        let counts =
            OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkCounts>(indices.counts);
        let diagnostics = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkDiagnostics>(
            indices.diagnostics);
        counts[0] = (SceneAbi::WorkCounts)0;
        diagnostics[0] = (SceneAbi::WorkDiagnostics)0;
    }
}
