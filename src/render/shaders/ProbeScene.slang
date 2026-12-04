#include "SceneLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::binding(0, 1)]]
ConstantBuffer<SceneAbi::SceneRoot> scene : register(b0, space1);
[[vk::push_constant]]
ConstantBuffer<SceneAbi::ProbeIndices> indices : register(b1, space1);

SceneAbi::ProbeResult ReadScene()
{
    SceneAbi::ProbeResult result = (SceneAbi::ProbeResult)0;
    result.revisionLow = scene.revisionLow;
    result.revisionHigh = scene.revisionHigh;
    result.serialLow = scene.serialLow;
    result.serialHigh = scene.serialHigh;

    if (indices.instanceSlot >= scene.instanceCapacity)
    {
        return result;
    }
    let instances = OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::InstanceRecord>(
        scene.instances);
    let instance = instances[indices.instanceSlot];
    if (instance.generation == 0 || instance.geometrySlot >= scene.geometryCapacity)
    {
        return result;
    }
    let geometries = OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::GeometryRecord>(
        scene.geometries);
    let geometry = geometries[instance.geometrySlot];
    if (geometry.generation == 0 || geometry.generation != instance.geometryGeneration ||
        indices.sectionIndex >= geometry.sectionCount ||
        instance.materialMapBase > scene.materialMapCapacity)
    {
        return result;
    }
    if (geometry.sectionCount > scene.materialMapCapacity - instance.materialMapBase)
    {
        return result;
    }
    let maps = OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::MaterialMapRecord>(
        scene.materialMaps);
    let mapping = maps[instance.materialMapBase + indices.sectionIndex];
    if (mapping.materialSlot >= scene.materialCapacity)
    {
        return result;
    }
    let materials = OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::MaterialRecord>(
        scene.materials);
    let material = materials[mapping.materialSlot];
    if (material.generation == 0 || material.generation != mapping.materialGeneration)
    {
        return result;
    }

    result.valid = 1;
    result.instanceSlot = indices.instanceSlot;
    result.instanceGeneration = instance.generation;
    result.geometrySlot = instance.geometrySlot;
    result.geometryGeneration = geometry.generation;
    result.materialSlot = mapping.materialSlot;
    result.materialGeneration = material.generation;
    result.flags = instance.flags;
    result.vertexCount = geometry.vertexCount;
    result.triangleCount = geometry.triangleCount;
    result.sectionCount = geometry.sectionCount;
    result.materialMapBase = instance.materialMapBase;
    result.baseColor = material.baseColor;
    result.boundsMin = geometry.boundsMin;
    result.boundsMax = geometry.boundsMax;
    result.transformedPoint = mul(instance.objectToWorld, float4(1.0, 2.0, 3.0, 1.0));
    return result;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void probeScene()
{
    let output = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::ProbeResult>(indices.output);
    output[0] = ReadScene();
}
