import sample_value;

RWStructuredBuffer<uint> outputBuffer;

[shader("compute")]
[numthreads(4, 2, 1)]
void writeBuffer(uint3 group : SV_GroupID, uint thread : SV_GroupIndex)
{
    // Dispatch along X, with one workgroup in Y and Z.
    uint index = group.x * 8 + thread;
    outputBuffer[index] = SampleValue(index) + 1;
}
