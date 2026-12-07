[shader("vertex")]
float4 makeVertex(uint vertex: SV_VertexID) : SV_Position
{
    // The first primitive covers (2,2), (11,2) and (2,10) in a 16x16 target.
    static const float2 positions[5] = { float2(-0.75, 0.75), float2(0.375, 0.75),
                                         float2(-0.75, -0.25), float2(0.75, -0.75),
                                         float2(0.875, 0.5) };
    return float4(positions[vertex], 0.5, 1);
}

[shader("fragment")]
float4 shadeTriangle() : SV_Target0
{
    return float4(0, 1, 0, 1);
}
