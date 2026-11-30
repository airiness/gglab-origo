#include "GraphOverlayAbi.h"
#include "origo/shader/Bindless.slangh"

using namespace SandboxOverlayAbi;
using namespace OrigoBindless;

[[vk::push_constant]] ConstantBuffer<CompositePush> composite : register(b1, space1);

[shader("vertex")]
float4 fullscreen(uint vertex : SV_VertexID) : SV_Position
{
    static const float2 corners[] = {float2(-1, -1), float2(-1, 3), float2(3, -1)};
    return float4(corners[vertex], 0, 1);
}

[shader("fragment")]
float4 shadeBackground() : SV_Target
{
    return ResolveTexture2D(composite.textureIndex)
        .SampleLevel(ResolveSampler(composite.samplerIndex), float2(0.5, 0.5), 0);
}
