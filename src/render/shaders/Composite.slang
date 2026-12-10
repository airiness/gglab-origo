#include "SceneLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::CompositeIndices> composite : register(b1, space1);

[shader("vertex")]
float4 fullscreen(uint vertex: SV_VertexID) : SV_Position
{
    static const float2 corners[] = { float2(-1, -1), float2(-1, 3), float2(3, -1) };
    return float4(corners[vertex], 0, 1);
}

float EncodeSrgb(float linear)
{
    return linear <= 0.0031308 ? 12.92 * linear : 1.055 * pow(linear, 1.0 / 2.4) - 0.055;
}

[shader("fragment")]
float4 compositeColor(float4 position: SV_Position) : SV_Target
{
    int2 pixel = int2(position.xy);
    float4 color = OrigoBindless::ResolveTexture2D(composite.color).Load(int3(pixel, 0));
    if (composite.encodeSrgb != 0)
    {
        color.rgb = float3(EncodeSrgb(color.r), EncodeSrgb(color.g), EncodeSrgb(color.b));
    }
    return color;
}
