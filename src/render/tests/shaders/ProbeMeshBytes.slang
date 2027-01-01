#include "MeshProbeLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneTestAbi::MeshProbe> probe : register(b1, space1);

struct ProbeVertex
{
    float4 position : SV_Position;
};

[shader("mesh")]
[numthreads(1, 1, 1)]
[outputtopology("triangle")]
void emitProbe(out vertices ProbeVertex vertices[3], out indices uint3 triangles[1])
{
    SetMeshOutputCounts(3, 1);
    vertices[0].position = float4(-1, -1, 0, 1);
    vertices[1].position = float4(-1, 3, 0, 1);
    vertices[2].position = float4(3, -1, 0, 1);
    triangles[0] = uint3(0, 1, 2);
}

[shader("fragment")]
float4 writeBytes(ProbeVertex vertex) : SV_Target0
{
    uint i = (uint(vertex.position.y) * probe.width + uint(vertex.position.x)) & 255u;
    return float4(uint4(i, 255u - i, i ^ 85u, (i + 37u) & 255u)) / 255.0;
}
