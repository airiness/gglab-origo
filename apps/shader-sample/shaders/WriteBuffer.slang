import sample_value;

#include "SharedLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::binding(0, 1)]]
ConstantBuffer<ToolchainAbi::Transform> transform : register(b0, space1);
[[vk::push_constant]]
ConstantBuffer<ToolchainAbi::WriteBufferIndices> indices : register(b1, space1);

static const uint kGroupSizeX = 4;
static const uint kGroupSizeY = 2;
static const uint kGroupSizeZ = 1;
static const uint kThreadsPerGroup = kGroupSizeX * kGroupSizeY * kGroupSizeZ;

[shader("compute")]
[numthreads(kGroupSizeX, kGroupSizeY, kGroupSizeZ)]
void writeBuffer(uint3 group : SV_GroupID, uint thread : SV_GroupIndex)
{
    // Dispatch along X, with one workgroup in Y and Z.
    uint index = group.x * kThreadsPerGroup + thread;
    let output = OrigoBindless::ResolveStructuredUavUniform<uint>(indices.output);
    let records =
        OrigoBindless::ResolveStructuredBufferUniform<ToolchainAbi::Transform>(indices.records);
    let nested =
        OrigoBindless::ResolveStructuredBufferUniform<ToolchainAbi::Nested>(indices.nested);
    let record = records[1];
    float nestedWeight = nested[1].values[1][0].weight;
    float4 position = mul(transform.matrix, float4(record.translation, 1.0));
    output[index] = SampleValue(index) + 1 + uint(position.x + record.weight + nestedWeight);
    if (index == 0)
    {
        let outputBase = kThreadsPerGroup;
        output[outputBase + 0] = asuint(record.translation.x);
        output[outputBase + 1] = asuint(record.translation.y);
        output[outputBase + 2] = asuint(record.translation.z);
        output[outputBase + 3] = asuint(record.weight);
        output[outputBase + 4] = asuint(nestedWeight);
        output[outputBase + 5] = asuint(position.x);
        output[outputBase + 6] = asuint(position.y);
        output[outputBase + 7] = asuint(position.z);
        output[outputBase + 8] = asuint(position.w);
    }
}
