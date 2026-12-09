#include "GraphCompositeAbi.h"
#include "origo/shader/Bindless.slangh"

using namespace SandboxOverlayAbi;
using namespace OrigoBindless;

[[vk::push_constant]]
ConstantBuffer<CompositePush> composite : register(b1, space1);

[shader("vertex")]
float4 fullscreen(uint vertex: SV_VertexID) : SV_Position
{
    static const float2 corners[] = { float2(-1, -1), float2(-1, 3), float2(3, -1) };
    return float4(corners[vertex], 0, 1);
}

[shader("fragment")]
float4 shadeBackground(float4 position: SV_Position) : SV_Target
{
    uint2 pixel = uint2(position.xy);
#ifdef ORIGO_DIAGNOSTIC_QUADRANTS
    bool right = pixel.x >= composite.halfWidth;
    if (pixel.y < composite.halfHeight)
    {
        return right ? float4(0, 1, 0, 1) : float4(1, 0, 0, 1);
    }
    return right ? float4(1, 1, 0, 1) : float4(0, 0, 1, 1);
#else
    return ResolveTexture2D(composite.textureIndex).Load(int3(pixel, 0));
#endif
}
