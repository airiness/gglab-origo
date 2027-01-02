#include "ColorInputs.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<ColorInputs> inputs : register(b1, space1);

[shader("vertex")]
float4 fullscreen(uint vertex: SV_VertexID) : SV_Position
{
    static const float2 corners[] = { float2(-1, -1), float2(-1, 3), float2(3, -1) };
    return float4(corners[vertex], 0, 1);
}

[shader("fragment")]
float4 swapChannels(float4 position: SV_Position) : SV_Target
{
    int3 pixel = int3(int2(position.xy), 0);
    return OrigoBindless::ResolveTexture2D(inputs.source).Load(pixel).bgra;
}
