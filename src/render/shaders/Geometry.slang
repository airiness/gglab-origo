#include "SceneLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::binding(0, 1)]]
ConstantBuffer<SceneAbi::SceneViewConstants> view : register(b0, space1);
[[vk::push_constant]]
ConstantBuffer<SceneAbi::GeometryDrawIndices> draw : register(b1, space1);

struct GeometryVertex
{
    float4 position : SV_Position;
    nointerpolation float4 color : COLOR0;
    float3 normal : TEXCOORD0;
};

[shader("vertex")]
GeometryVertex pullVertex(uint vertex: SV_VertexID)
{
    let scene = view.scene;
    let instances =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::InstanceRecord>(scene.instances);
    let instance = instances[draw.instanceSlot];
    let geometries =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::GeometryRecord>(scene.geometries);
    let geometry = geometries[instance.geometrySlot];
    let maps = OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::MaterialMapRecord>(
        scene.materialMaps);
    let mapping = maps[instance.materialMapBase + draw.sectionIndex];
    let materials =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::MaterialRecord>(scene.materials);
    let material = materials[mapping.materialSlot];

    GeometryVertex output;
    output.normal = float3(0);
    if (geometry.generation != instance.geometryGeneration ||
        (geometry.flags & SceneAbi::kGeometryHasData) == 0 ||
        material.generation != mapping.materialGeneration)
    {
        output.position = float4(2, 2, 0, 1);
        output.color = float4(0, 0, 0, 1);
        return output;
    }
    let mesh = OrigoBindless::ResolveRawBuffer(draw.geometryData);
    uint index = mesh.Load(geometry.indexOffsetBytes + (draw.firstIndex + vertex) * 4);
    float3 position = asfloat(mesh.Load3(geometry.positionOffsetBytes + index * 12));
    output.position = mul(view.worldToClip, mul(instance.objectToWorld, float4(position, 1)));
    output.color = float4(material.baseColor.rgb, 1);
    if (view.lightEnabled != 0 && (geometry.flags & SceneAbi::kGeometryHasNormals) != 0)
    {
        let normal = asfloat(mesh.Load3(geometry.normalOffsetBytes + index * 12));
        output.normal = normal.x * draw.normalToWorldX.xyz + normal.y * draw.normalToWorldY.xyz +
                        normal.z * draw.normalToWorldZ.xyz;
    }
    return output;
}

[shader("fragment")]
float4 shadeGeometry(GeometryVertex vertex) : SV_Target
{
    if (view.lightEnabled == 0)
    {
        return vertex.color;
    }
    let lengthSquared = dot(vertex.normal, vertex.normal);
    float diffuse = 0;
    if (lengthSquared > 0)
    {
        diffuse =
            saturate(dot(vertex.normal * rsqrt(lengthSquared), view.lightDirectionIntensity.xyz));
    }
    let light = view.ambientLight + view.lightDirectionIntensity.w * diffuse;
    return float4(saturate(vertex.color.rgb * light), 1);
}
