#include "GeometryAccess.slangh"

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
    GeometryVertex output;
    output.normal = float3(0);
    output.position = float4(2, 2, 0, 1);
    output.color = float4(0, 0, 0, 1);
    if (draw.instanceSlot >= scene.instanceCapacity)
    {
        return output;
    }
    let instances =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::InstanceRecord>(scene.instances);
    let instance = instances[draw.instanceSlot];
    let storage = OrigoBindless::ResolveRawBuffer(draw.geometryData);
    ResolvedGeometry geometry;
    if (instance.generation == 0 ||
        !ResolveGeometry(scene, instance, storage, view.geometryStorageBytes, geometry))
    {
        return output;
    }
    uint materialSlot;
    SceneAbi::MaterialRecord material;
    if (draw.sectionIndex >= geometry.description.sectionCount ||
        !ResolveMaterial(scene, instance, draw.sectionIndex, materialSlot, material) ||
        vertex > 0xffffffffu - draw.firstIndex)
    {
        return output;
    }
    uint index;
    float3 position;
    if (!LoadIndex(storage, geometry, draw.firstIndex + vertex, index))
    {
        return output;
    }
    if (!LoadPosition(storage, geometry, index, position))
    {
        return output;
    }
    if (view.lightEnabled != 0)
    {
        float3 normal;
        if (!LoadNormal(storage, geometry, index, normal))
        {
            return output;
        }
        output.normal = normal.x * draw.normalToWorldX.xyz + normal.y * draw.normalToWorldY.xyz +
                        normal.z * draw.normalToWorldZ.xyz;
    }
    output.position = mul(view.worldToClip, mul(instance.objectToWorld, float4(position, 1)));
    output.color = float4(material.baseColor.rgb, 1);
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
