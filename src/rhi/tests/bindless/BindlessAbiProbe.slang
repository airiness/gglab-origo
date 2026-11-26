struct PassData
{
    uint workTable;
    uint materialTable;
    uint value;
    uint padding;
};

struct PushData
{
    uint firstWork;
    uint output;
    uint value;
    uint padding;
};

struct Material
{
    uint textureIndex;
    uint samplerIndex;
    uint rawIndex;
    uint structuredIndex;
};

struct Record
{
    uint4 rgba;
    uint raw;
    uint structured;
    uint pass;
    uint push;
};

[[vk::binding(0, 1)]] ConstantBuffer<PassData> passData : register(b0, space1);
[[vk::push_constant]] ConstantBuffer<PushData> pushData : register(b1, space1);

[shader("compute")]
[numthreads(4, 1, 1)]
void main(uint lane : SV_GroupIndex)
{
    let work = DescriptorHandle<StructuredBuffer<uint>>(uint2(passData.workTable, 0));
    let materials = DescriptorHandle<StructuredBuffer<Material>>(uint2(passData.materialTable, 0));
    let material = (*materials)[(*work)[pushData.firstWork + lane]];
    let texture = DescriptorHandle<Texture2D<float4>>(uint2(NonUniformResourceIndex(material.textureIndex), 0));
    let sampler = DescriptorHandle<SamplerState>(uint2(NonUniformResourceIndex(material.samplerIndex), 0));
    let raw = DescriptorHandle<ByteAddressBuffer>(uint2(NonUniformResourceIndex(material.rawIndex), 0));
    let structured = DescriptorHandle<StructuredBuffer<uint4>>(uint2(NonUniformResourceIndex(material.structuredIndex), 0));
    let output = DescriptorHandle<RWStructuredBuffer<Record>>(uint2(pushData.output, 0));

    Record result;
    result.rgba = uint4(round((*texture).SampleLevel(*sampler, float2(0.375, 0.5), 0) * 255.0));
    result.raw = (*raw).Load(4);
    result.structured = (*structured)[1].x;
    result.pass = passData.value;
    result.push = pushData.value;
    (*output)[lane] = result;
}
