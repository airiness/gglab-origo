#include "FixedWorkLayout.h"
#include "../../shaders/ObjectFrustum.slangh"
#include "origo/shader/Bindless.slangh"

[[vk::binding(0, 1)]]
ConstantBuffer<SceneAbi::SceneViewConstants> view : register(b0, space1);
[[vk::push_constant]]
ConstantBuffer<SceneAbi::AppendWorkIndices> indices : register(b1, space1);

uint reserveWork(uint slot, inout SceneTestAbi::WorkReservation record)
{
    let scene = view.scene;
    let instances =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::InstanceRecord>(scene.instances);
    var instance = instances[slot];
#if defined(ORIGO_RECORD_RESERVATIONS)
    // Corrupt only the local input to exercise the real range check.
    let invalidSlot = indices.inspectionParameter;
    if (slot == invalidSlot)
    {
        instance.geometrySlot = scene.geometryCapacity;
    }
#endif
    if (instance.generation == 0)
    {
        return SceneTestAbi::kWorkEmpty;
    }
    if ((instance.flags & SceneAbi::kRasterEnabled) == 0)
    {
        return SceneTestAbi::kWorkDisabled;
    }

    let counts = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkCounts>(indices.counts);
    if (instance.geometrySlot >= scene.geometryCapacity)
    {
        InterlockedAdd(counts[0].invalidInputs, 1);
        return SceneTestAbi::kWorkInvalid;
    }
    let geometries =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::GeometryRecord>(scene.geometries);
    let geometry = geometries[instance.geometrySlot];
    let n = geometry.sectionCount;
    if (geometry.generation == 0 || geometry.generation != instance.geometryGeneration || n == 0 ||
        instance.materialMapBase > scene.materialMapCapacity ||
        n > scene.materialMapCapacity - instance.materialMapBase)
    {
        InterlockedAdd(counts[0].invalidInputs, 1);
        return SceneTestAbi::kWorkInvalid;
    }
    InterlockedAdd(counts[0].testedInstances, 1);
    uint outcome = SceneTestAbi::kWorkPassed;
    if (indices.frustumCulling != 0)
    {
        let decision = ObjectFrustum::Test(view.worldToClip, instance.objectToWorld,
                                           geometry.boundsMin.xyz, geometry.boundsMax.xyz);
        if (decision == ObjectFrustum::Decision.Reject)
        {
            return SceneTestAbi::kWorkCulled;
        }
        if (decision == ObjectFrustum::Decision.Fallback)
        {
            outcome = SceneTestAbi::kWorkFallback;
            let diagnostics = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkDiagnostics>(
                indices.diagnostics);
            InterlockedAdd(diagnostics[0].numericFallbacks, 1);
        }
    }
    InterlockedAdd(counts[0].passedInstances, 1);

    // Disjoint frozen map intervals bound the sum of all reservations by the map capacity.
    let capacity = indices.capacity;
    uint base;
    InterlockedAdd(counts[0].requestedCount, n, base);
    record.reservationBase = base;
    record.requestedSections = n;
    let fit = base < capacity ? min(n, capacity - base) : 0;
    let items = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkItem>(indices.items);
    for (uint section = 0; section < fit; ++section)
    {
        SceneAbi::WorkItem item;
        item.instanceSlot = slot;
        item.sectionIndex = section;
        item.instanceGeneration = instance.generation;
        item.geometryGeneration = geometry.generation;
        items[base + section] = item;
        ++record.writtenSections;
    }
    return outcome;
}

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void appendWork(uint3 thread: SV_DispatchThreadID)
{
    let scene = view.scene;
    let diagnostics =
        OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkDiagnostics>(indices.diagnostics);
    if (thread.x == 0)
    {
        diagnostics[0].observedSequenceLow = scene.serialLow;
        diagnostics[0].observedSequenceHigh = scene.serialHigh;
    }
    if (thread.x >= scene.instanceCapacity)
    {
        return;
    }
    SceneTestAbi::WorkReservation record = (SceneTestAbi::WorkReservation)0;
    let decision = reserveWork(thread.x, record);
#if defined(ORIGO_RECORD_RESERVATIONS)
    record.decision = decision;
    let records = OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::WorkReservation>(
        indices.instanceData);
    records[thread.x] = record;
#endif
}
