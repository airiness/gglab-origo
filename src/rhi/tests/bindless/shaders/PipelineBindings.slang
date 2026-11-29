#include "BindlessProbeShared.h"
#include "origo/shader/Bindless.slangh"

using namespace BindlessProbeAbi;
using namespace OrigoBindless;

[[vk::binding(0, 1)]] ConstantBuffer<PassData> passData : register(b0, space1);
[[vk::push_constant]] ConstantBuffer<PushData> pushData : register(b1, space1);

uint3 ReadMarkers()
{
    let input = ResolveStructuredBufferUniform<uint>(passData.workTable);
    return uint3(passData.value, pushData.value, input[pushData.firstWork]);
}

[shader("vertex")]
float4 fullScreenTriangle(uint vertex : SV_VertexID) : SV_Position
{
    float2 xy = float2((vertex << 1) & 2, vertex & 2);
    return float4(xy * 2.0 - 1.0, 0, 1);
}

[shader("fragment")]
float4 drawMarkers() : SV_Target0
{
    let values = ReadMarkers();
#ifdef ORIGO_SWIZZLE_MARKERS
    return float4(float3(values.zxy) / 255.0, 1);
#else
    return float4(float3(values) / 255.0, 1);
#endif
}

[shader("compute")]
[numthreads(1, 1, 1)]
void writeMarkers()
{
    let values = ReadMarkers();
    let output = ResolveStructuredUavUniform<uint>(pushData.output);
    output[0] = values.x | (values.y << 8) | (values.z << 16);
}
