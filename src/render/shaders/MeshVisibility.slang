#include "Visibility.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::MeshDrawIndices> draw : register(b1, space1);

struct VisibilityVertex
{
    float4 position : SV_Position;
    nointerpolation uint code : TEXCOORD0;
};

VisibilityVertex ProjectPosition(float3 position, SceneAbi::InstanceRecord instance, uint code)
{
    VisibilityVertex vertex;
    vertex.position = mul(view.worldToClip, mul(instance.objectToWorld, float4(position, 1)));
    vertex.code = code;
    return vertex;
}

groupshared uint invalidGroup;

[shader("mesh")]
[numthreads(SceneAbi::kMeshTrianglesPerGroup, 1, 1)]
[outputtopology("triangle")]
void emitMesh(uint3 id: SV_GroupID, uint local: SV_GroupIndex,
              out vertices VisibilityVertex vertices[SceneAbi::kMeshVerticesPerGroup],
              out indices uint3 triangles[SceneAbi::kMeshTrianglesPerGroup])
{
    if (local == 0)
    {
        invalidGroup = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    let groupIndex = id.y * SceneAbi::kMeshRowWidth + id.x;
    let storage = OrigoBindless::ResolveRawBuffer(draw.geometryData);
    VisibilityGroup group;
    let valid = LoadVisibilityGroup(draw, groupIndex, storage, group);
    VisibilityTriangle triangle = (VisibilityTriangle)0;
    if (valid && local < group.triangleCount)
    {
        if (!LoadVisibilityTriangle(storage, group, local, triangle))
        {
            InterlockedOr(invalidGroup, 1u);
        }
    }
    // Every lane must agree on the counts, including the inactive lanes in a short last group.
    GroupMemoryBarrierWithGroupSync();
    let count = valid && invalidGroup == 0 ? group.triangleCount : 0;
    SetMeshOutputCounts(count * SceneAbi::kTriangleCorners, count);
    if (local < count)
    {
        let first = local * SceneAbi::kTriangleCorners;
        let code = (groupIndex << SceneAbi::kVisibilityTriangleBits) | local;
        vertices[first] = ProjectPosition(triangle.a, group.instance, code);
        vertices[first + 1] = ProjectPosition(triangle.b, group.instance, code);
        vertices[first + 2] = ProjectPosition(triangle.c, group.instance, code);
        triangles[local] = uint3(first, first + 1, first + 2);
    }
}

[shader("fragment")]
float4 writeVisibility(VisibilityVertex vertex) : SV_Target0
{
    let code = vertex.code;
    return float4(uint4(code, code >> 8, code >> 16, code >> 24) & 255u) / 255.0;
}
