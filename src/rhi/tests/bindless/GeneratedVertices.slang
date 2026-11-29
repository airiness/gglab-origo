#include "BindlessProbeShared.h"
#include "origo/shader/Bindless.slangh"

using namespace BindlessProbeAbi;
using namespace OrigoBindless;

[[vk::push_constant]] ConstantBuffer<GeneratedVerticesPush> pushData : register(b1, space1);

[shader("compute")]
[numthreads(3, 1, 1)]
void generateTriangle(uint vertex : SV_GroupIndex)
{
    static const float2 corners[3] = {float2(2, 2), float2(14, 2), float2(2, 14)};
    const float2 pixel = corners[vertex] + float2(16 * pushData.triangleIndex, 0);
    const float2 clip = pixel * float2(2.0 / 32.0, -2.0 / 16.0) + float2(-1, 1);
    const float2 color = pushData.triangleIndex == 0 ? float2(1, 0) : float2(0, 1);
    let vertices = ResolveStructuredUavUniform<GeneratedVertex>(pushData.descriptorIndex);
    vertices[vertex].positionAndColor = float4(clip, color);
}

[shader("compute")]
[numthreads(3, 1, 1)]
void shiftTriangle(uint vertex : SV_GroupIndex)
{
    let vertices = ResolveStructuredUavUniform<GeneratedVertex>(pushData.descriptorIndex);
    float4 data = vertices[vertex].positionAndColor;
    data.x += 1.0;
    vertices[vertex].positionAndColor = data;
}

struct VertexOutput
{
    float4 position : SV_Position;
    float2 color : TEXCOORD0;
};

[shader("vertex")]
VertexOutput pullVertex(uint vertex : SV_VertexID)
{
    let vertices = ResolveStructuredBufferUniform<GeneratedVertex>(pushData.descriptorIndex);
    const float4 data = vertices[vertex].positionAndColor;
    VertexOutput output;
    output.position = float4(data.xy, 0, 1);
    output.color = data.zw;
    return output;
}

[shader("fragment")]
float4 shadeTriangle(VertexOutput input) : SV_Target0
{
    return float4(input.color, input.color.y, 1);
}
