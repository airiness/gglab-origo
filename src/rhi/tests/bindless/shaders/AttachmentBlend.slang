#include "BindlessProbeShared.h"

[[vk::push_constant]]
ConstantBuffer<BindlessProbeAbi::AttachmentBlendDraw> drawData : register(b1, space1);

[shader("vertex")]
float4 vertex(uint index: SV_VertexID) : SV_Position
{
    const float2 corners[3] = { float2(-1, 1), float2(-1, -3), float2(3, 1) };
    return float4(corners[index], drawData.colorAndDepth.w, 1.0);
}

[shader("fragment")]
float4 fragment() : SV_Target0
{
    return float4(drawData.colorAndDepth.xyz, 2.0 / 3.0);
}
