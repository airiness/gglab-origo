#include "GraphOverlayAbi.h"
#include "origo/shader/Bindless.slangh"

using namespace SandboxOverlayAbi;
using namespace OrigoBindless;

[[vk::push_constant]]
ConstantBuffer<OverlayPush> overlay : register(b1, space1);

struct OverlayVertex
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
};

float3 SrgbToLinear(float3 color)
{
    return select(color <= 0.04045, color / 12.92, pow((color + 0.055) / 1.055, 2.4));
}

[shader("vertex")]
OverlayVertex pullVertex(uint vertex: SV_VertexID)
{
    let vertices = ResolveRawBuffer(overlay.vertices);
    const uint offset = (overlay.vertexBase + vertex) * sizeof(PackedOverlayVertex);
    let packed = vertices.Load<PackedOverlayVertex>(offset);
    OverlayVertex result;
    result.position = float4(
        float2(packed.x, packed.y) * float2(overlay.scaleX, overlay.scaleY) + float2(-1, 1), 0, 1);
    result.uv = float2(packed.u, packed.v);
    result.color = float4((packed.rgba >> uint4(0, 8, 16, 24)) & 255) / 255.0;
    if (overlay.decodeSrgb != 0)
    {
        result.color.rgb = SrgbToLinear(result.color.rgb);
    }
    return result;
}

[shader("fragment")]
float4 shadeOverlay(OverlayVertex input) : SV_Target
{
    const float coverage = ResolveTexture2D(overlay.textureIndex)
                               .SampleLevel(ResolveSampler(overlay.samplerIndex), input.uv, 0)
                               .a;
    return float4(input.color.rgb, input.color.a * coverage);
}
