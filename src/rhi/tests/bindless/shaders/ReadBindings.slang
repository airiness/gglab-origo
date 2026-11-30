#include "BindlessProbeShared.h"
#include "origo/shader/Bindless.slangh"

using namespace BindlessProbeAbi;
using namespace OrigoBindless;

[[vk::binding(0, 1)]] ConstantBuffer<PassData> passData : register(b0, space1);
[[vk::push_constant]] ConstantBuffer<PushData> pushData : register(b1, space1);

[shader("compute")]
[numthreads(4, 1, 1)]
void main(uint lane : SV_GroupIndex)
{
    let work = ResolveStructuredBufferUniform<uint>(passData.workTable);
    let materials = ResolveStructuredBufferUniform<Material>(passData.materialTable);
    let material = materials[work[pushData.firstWork + lane]];
    let texture = ResolveTexture2D(material.textureIndex);
    let sampler = ResolveSampler(material.samplerIndex);
    let raw = ResolveRawBuffer(material.rawIndex);
    let structured = ResolveStructuredBuffer<Values>(material.structuredIndex);
    let output = ResolveStructuredUavUniform<Record>(pushData.output);

    Record result;
    result.rgba = uint4(round(texture.SampleLevel(sampler, float2(0.375, 0.5), 0) * 255.0));
    result.raw = raw.Load(4);
    result.structured = structured[1].data.x;
    result.pass = passData.value;
    result.push = pushData.value;
    output[lane] = result;
}
