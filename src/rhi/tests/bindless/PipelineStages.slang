#include "origo/shader/Bindless.slangh"

[shader("vertex")]
float4 makeVertex(uint vertex : SV_VertexID, uint instance : SV_InstanceID) : SV_Position
{
    float2 xy = float2((vertex << 1) & 2, vertex & 2);
    return float4(xy * 2.0 - 1.0 + float2(2.0 * instance, 0), 0, 1);
}

[shader("fragment")]
float4 color() : SV_Target0
{
    return float4(0, 1, 0, 1);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void writeValue()
{
    let output = OrigoBindless::ResolveStructuredUavUniform<uint>(1);
    output[0] = 0x12345678;
}
