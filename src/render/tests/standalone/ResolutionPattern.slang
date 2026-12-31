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
float4 pattern(float4 position: SV_Position) : SV_Target
{
    // An uncovered corner selects the alpha ramp without changing the geometry.
    float alpha = OrigoBindless::ResolveTexture2D(inputs.source).Load(int3(0, 0, 0)).a;
    float2 high = step(float2(1), position.xy);
    return float4(high * 0.8, 32.0 / 255.0, alpha < 1.0 ? high.x * high.y : 1.0);
}
