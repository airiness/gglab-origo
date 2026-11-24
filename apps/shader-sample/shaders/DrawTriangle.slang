struct VertexOutput
{
    float4 position : SV_Position;
};

[shader("vertex")]
VertexOutput drawTriangle(uint vertex : SV_VertexID)
{
    VertexOutput output;
    float2 xy = float2((vertex << 1) & 2, vertex & 2);
    output.position = float4(xy * 2.0 - 1.0, 0.0, 1.0);
    return output;
}

[shader("fragment")]
float4 shadeTriangle() : SV_Target0
{
    return float4(0.0, 0.5, 1.0, 1.0);
}
