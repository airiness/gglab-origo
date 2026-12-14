#include "GeometryAccess.slangh"

[[vk::binding(0, 1)]]
ConstantBuffer<SceneAbi::SceneViewConstants> view : register(b0, space1);
[[vk::push_constant]]
ConstantBuffer<SceneAbi::GeometryProbeIndices> query : register(b1, space1);

// Sample the third corner of the first triangle, independently of direct draw arguments.
uint ReadCorner(inout SceneAbi::GeometryProbeResult result)
{
    let scene = view.scene;
    if (query.instanceSlot >= scene.instanceCapacity)
    {
        return 1;
    }
    let instances =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::InstanceRecord>(scene.instances);
    let instance = instances[query.instanceSlot];
    if (instance.generation == 0 || (instance.flags & SceneAbi::kRasterEnabled) == 0)
    {
        return 1;
    }
    let storage = OrigoBindless::ResolveRawBuffer(query.geometryData);
    ResolvedGeometry geometry;
    if (!ResolveGeometry(scene, instance, storage, view.geometryStorageBytes, geometry))
    {
        return 2;
    }
    result.address = geometry.address;
    uint2 section;
    if (!LoadSection(storage, geometry, query.sectionIndex, section) || section.x > 0x55555554u)
    {
        return 3;
    }
    result.firstTriangle = section.x;
    result.triangleCount = section.y;
    SceneAbi::MaterialRecord material;
    if (!ResolveMaterial(scene, instance, query.sectionIndex, result.materialSlot, material))
    {
        return 4;
    }
    result.materialGeneration = material.generation;
    result.baseColor = material.baseColor;
    uint first = section.x * 3;
    if (!LoadIndex(storage, geometry, first, result.index0) ||
        !LoadIndex(storage, geometry, first + 1, result.index1) ||
        !LoadIndex(storage, geometry, first + 2, result.index2))
    {
        return 5;
    }
    float3 position;
    if (!LoadPosition(storage, geometry, result.index2, position))
    {
        return 6;
    }
    result.position = float4(position, 1);
    if ((geometry.address.flags & SceneAbi::kAddressHasNormals) != 0)
    {
        float3 normal;
        if (!LoadNormal(storage, geometry, result.index2, normal))
        {
            return 7;
        }
        result.normal = float4(normal, 0);
    }
    return 0;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void probeGeometry()
{
    let output =
        OrigoBindless::ResolveStructuredUavUniform<SceneAbi::GeometryProbeResult>(query.output);
    SceneAbi::GeometryProbeResult result = (SceneAbi::GeometryProbeResult)0;
    result.status = ReadCorner(result);
    output[0] = result;
}
