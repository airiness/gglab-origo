#include "FixedWorkLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::binding(0, 1)]]
ConstantBuffer<SceneAbi::SceneViewConstants> view : register(b0, space1);
[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void buildFixedWork(uint3 thread: SV_DispatchThreadID)
{
    let scene = view.scene;
    if (thread.x >= scene.instanceCapacity)
    {
        return;
    }
    let instances =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::InstanceRecord>(scene.instances);
    let instance = instances[thread.x];
    if (instance.generation == 0 || (instance.flags & SceneAbi::kRasterEnabled) == 0 ||
        instance.geometrySlot >= scene.geometryCapacity)
    {
        return;
    }
    let geometries =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::GeometryRecord>(scene.geometries);
    let geometry = geometries[instance.geometrySlot];
    if (geometry.generation == 0 || geometry.generation != instance.geometryGeneration ||
        geometry.sectionCount == 0 || instance.materialMapBase > scene.materialMapCapacity)
    {
        return;
    }
    if (geometry.sectionCount > scene.materialMapCapacity - instance.materialMapBase)
    {
        return;
    }

    // Each live instance owns a disjoint material map interval in this publication.
    let output = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkItem>(indices.table);
    for (uint section = 0; section < geometry.sectionCount; ++section)
    {
        SceneAbi::WorkItem item;
        item.instanceSlot = thread.x;
        item.sectionIndex = section;
        item.instanceGeneration = instance.generation;
        item.geometryGeneration = geometry.generation;
        output[instance.materialMapBase + section] = item;
    }
}
