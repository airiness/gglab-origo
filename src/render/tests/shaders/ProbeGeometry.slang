#include "../../shaders/GeometryAccess.slangh"
#include "GeometryProbeLayout.h"

[[vk::binding(0, 1)]]
ConstantBuffer<SceneAbi::SceneViewConstants> view : register(b0, space1);
[[vk::push_constant]]
ConstantBuffer<SceneTestAbi::GeometryProbeIndices> query : register(b1, space1);

// Sample the third corner of the first triangle, independently of direct draw arguments.
uint ReadCorner(inout SceneTestAbi::GeometryProbeResult result)
{
    let scene = view.scene;
    if (query.instanceSlot >= scene.instanceCapacity)
    {
        return SceneTestAbi::kInvalidInstance;
    }
    let instances =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::InstanceRecord>(scene.instances);
    let instance = instances[query.instanceSlot];
    if (instance.generation == 0 || (instance.flags & SceneAbi::kRasterEnabled) == 0)
    {
        return SceneTestAbi::kInvalidInstance;
    }
    let storage = OrigoBindless::ResolveRawBuffer(query.geometryData);
    ResolvedGeometry geometry;
    if (!ResolveGeometry(scene, instance, storage, view.geometryStorageBytes, geometry))
    {
        return SceneTestAbi::kInvalidGeometry;
    }
    result.address = geometry.address;
    uint2 section;
    // The final corner must fit, not just the first index.
    const uint lastTriangle =
        (0xffffffffu - (SceneAbi::kTriangleCorners - 1)) / SceneAbi::kTriangleCorners;
    if (!LoadSection(storage, geometry, query.sectionIndex, section) || section.x > lastTriangle)
    {
        return SceneTestAbi::kInvalidSection;
    }
    result.firstTriangle = section.x;
    result.triangleCount = section.y;
    SceneAbi::MaterialRecord material;
    if (!ResolveMaterial(scene, instance, query.sectionIndex, result.materialSlot, material))
    {
        return SceneTestAbi::kInvalidMaterial;
    }
    result.materialGeneration = material.generation;
    result.baseColor = material.baseColor;
    uint first = section.x * SceneAbi::kTriangleCorners;
    if (!LoadIndex(storage, geometry, first, result.index0) ||
        !LoadIndex(storage, geometry, first + 1, result.index1) ||
        !LoadIndex(storage, geometry, first + 2, result.index2))
    {
        return SceneTestAbi::kInvalidIndex;
    }
    float3 position;
    if (!LoadPosition(storage, geometry, result.index2, position))
    {
        return SceneTestAbi::kInvalidPosition;
    }
    result.position = float4(position, 1);
    if ((geometry.address.flags & SceneAbi::kAddressHasNormals) != 0)
    {
        float3 normal;
        if (!LoadNormal(storage, geometry, result.index2, normal))
        {
            return SceneTestAbi::kInvalidNormal;
        }
        result.normal = float4(normal, 0);
    }
    return SceneTestAbi::kSuccess;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void probeGeometry()
{
    let output =
        OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::GeometryProbeResult>(query.output);
    SceneTestAbi::GeometryProbeResult result = (SceneTestAbi::GeometryProbeResult)0;
    result.status = ReadCorner(result);
    output[0] = result;
}
