#include "BindlessProbeShared.h"
#include "origo/shader/Bindless.slangh"

using namespace BindlessProbeAbi;
using namespace OrigoBindless;

[[vk::push_constant]]
ConstantBuffer<SampledTextureIndices> drawData : register(b1, space1);

float4 ReadTexel()
{
    let texture = ResolveTexture2D(drawData.textureIndex);
    let sampler = ResolveSampler(drawData.samplerIndex);
    return texture.SampleLevel(sampler, float2(0.5, 0.5), 0.0);
}

float2 Corner(uint vertex)
{
    static const float2 corners[3] = { float2(-0.875, 0.75), float2(-0.875, -0.25),
                                       float2(-0.375, 0.75) };
    return corners[vertex];
}

[shader("vertex")]
float4 position(uint vertex: SV_VertexID) : SV_Position
{
    float2 clip = Corner(vertex);
    clip.x += ReadTexel().r;
    return float4(clip, 0.0, 1.0);
}

[shader("fragment")]
float4 color() : SV_Target
{
    return float4(0.0, ReadTexel().g, 0.0, 1.0);
}

[shader("vertex")]
float4 basePosition(uint vertex: SV_VertexID) : SV_Position
{
    return float4(Corner(vertex), 0.0, 1.0);
}

[shader("fragment")]
float4 cyan() : SV_Target
{
    return float4(0.0, 1.0, 1.0, 1.0);
}
