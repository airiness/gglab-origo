#include "ReverseZShared.h"
#include "origo/shader/Bindless.slangh"

using namespace BindlessProbeAbi;
using namespace OrigoBindless;

[[vk::binding(0, 1)]] ConstantBuffer<ReverseZPass> passData : register(b0, space1);
[[vk::push_constant]] ConstantBuffer<ReverseZDraw> drawData : register(b1, space1);

[shader("vertex")]
float4 projectVertex(uint vertex : SV_VertexID) : SV_Position
{
    let vertices = ResolveStructuredBufferUniform<ReverseZVertex>(drawData.vertexSrv);
    return mul(passData.projection, vertices[drawData.firstRecord + vertex].position);
}

[shader("fragment")]
float4 shadeFragment(float4 position : SV_Position) : SV_Target0
{
    // Store the viewport depth's IEEE-754 bytes in the diagnostic RGBA8 target.
    const uint bits = drawData.encodeDepth != 0 ? asuint(position.z) : drawData.packedColor;
    const uint4 bytes = (uint4(bits) >> uint4(0, 8, 16, 24)) & 0xffu;
    return float4(bytes) / 255.0;
}
