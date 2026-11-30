struct VertexOutput
{
    float4 position : SV_Position;
    float3 cornerWeights : TEXCOORD0;
    nointerpolation uint instance : TEXCOORD1;
};

[shader("vertex")]
VertexOutput makeVertex(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    VertexOutput output;
    output.instance = instance;
    if (vertex >= 3 || instance >= 2)
    {
        output.position = float4(2, 2, 0, 1);
        output.cornerWeights = float3(0, 0, 0);
        return output;
    }

    static const float2 corners[3] = {float2(2, 2), float2(14, 2), float2(2, 14)};
    const float2 pixel = corners[vertex] + float2(16 * instance, 0);
    const float2 clip = pixel * float2(2.0 / 32.0, -2.0 / 16.0) + float2(-1, 1);
    output.position = float4(clip, 0, 1);
    output.cornerWeights = float3(float(vertex == 0), float(vertex == 1), float(vertex == 2));
    return output;
}

[shader("fragment")]
float4 shadeTriangle(VertexOutput input) : SV_Target0
{
    const float3 weights = input.cornerWeights;
    float3 color = float3(1, 0, 0);
    if (weights.y > weights.x && weights.y >= weights.z)
    {
        color = float3(0, 1, 0);
    }
    else if (weights.z > weights.x && weights.z > weights.y)
    {
        color = float3(0, 0, 1);
    }
    return float4(input.instance == 0 ? color : 1.0 - color, 1);
}
