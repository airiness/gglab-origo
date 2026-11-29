struct VertexOutput
{
    float4 position : SV_Position;
};

[shader("vertex")]
VertexOutput drawTriangle(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    VertexOutput output;
    float2 xy = float2((vertex << 1) & 2, vertex & 2);
    output.position = float4(xy * 2.0 - 1.0, 0.0, 1.0);
    output.position.x += 2.0 * float(instance);
    return output;
}

[shader("fragment")]
float4 shadeTriangle() : SV_Target0
{
    return float4(0.0, 0.5, 1.0, 1.0);
}
