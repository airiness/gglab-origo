#include "FixedWorkLayout.h"
#include "origo/shader/Bindless.slangh"

#if defined(ORIGO_PRESERVE_LIST)
[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearCompactIndices> indices : register(b1, space1);
#else
[[vk::push_constant]]
ConstantBuffer<SceneTestAbi::ClearReservations> recording : register(b1, space1);
#endif

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void clearCompactWork(uint3 thread: SV_DispatchThreadID)
{
#if !defined(ORIGO_PRESERVE_LIST)
    let indices = recording.base;
    if (thread.x < indices.capacity)
    {
        let items = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkItem>(indices.items);
        SceneAbi::WorkItem item = (SceneAbi::WorkItem)0;
        let guard = recording.guard != 0;
        if (guard && thread.x == indices.capacity - 1)
        {
            item.instanceSlot = SceneTestAbi::kGuardSlot;
            item.sectionIndex = SceneTestAbi::kGuardSection;
            item.instanceGeneration = SceneTestAbi::kGuardInstanceGeneration;
            item.geometryGeneration = SceneTestAbi::kGuardGeometryGeneration;
        }
        items[thread.x] = item;
    }
#endif
#if defined(ORIGO_RECORD_RESERVATIONS)
    if (thread.x < recording.instanceCapacity)
    {
        let records = OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::WorkReservation>(
            recording.reservations);
        records[thread.x] = (SceneTestAbi::WorkReservation)0;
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
