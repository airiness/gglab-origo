import sample_value;

#include "SharedLayout.h"

RWStructuredBuffer<uint> outputBuffer;
ConstantBuffer<ToolchainAbi::Transform> transform;
StructuredBuffer<ToolchainAbi::Transform> records;
ConstantBuffer<ToolchainAbi::Tail> unusedTail;
StructuredBuffer<ToolchainAbi::Nested> nested;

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
    uint seed = SampleValue(index) + 1;
    float4 position = mul(transform.matrix, float4(records[1].translation, 1.0));
    outputBuffer[index] = seed + uint(position.x + records[1].weight + nested[1].values[1][0].weight);
}
