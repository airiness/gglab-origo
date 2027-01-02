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

float4 ReadScene(float2 center)
{
    let image = OrigoBindless::ResolveTexture2D(composite.color);
    if (composite.sourceWidth == 0)
    {
        return image.Load(int3(int2(center), 0));
    }
    float2 local = center - float2(composite.left, composite.top);
    float2 size = float2(composite.width, composite.height);
    if (any(local < 0) || any(local >= size))
    {
        return float4(0, 0, 0, 1);
    }
    int2 source = int2(composite.sourceWidth, composite.sourceHeight);
    float2 p = local * (float2(source) / size) - 0.5;
    int2 base = int2(floor(p));
    int2 lo = clamp(base, int2(0), source - 1);
    int2 hi = clamp(base + 1, int2(0), source - 1);
    float2 weight = frac(p);
    float4 upper = lerp(image.Load(int3(lo, 0)), image.Load(int3(hi.x, lo.y, 0)), weight.x);
    float4 lower = lerp(image.Load(int3(lo.x, hi.y, 0)), image.Load(int3(hi, 0)), weight.x);
    return lerp(upper, lower, weight.y);
}

[shader("fragment")]
float4 compositeColor(float4 position: SV_Position) : SV_Target
{
    float4 color = ReadScene(position.xy);
    if (composite.encodeSrgb != 0)
    {
        color.rgb = float3(EncodeSrgb(color.r), EncodeSrgb(color.g), EncodeSrgb(color.b));
    }
    return color;
}
