#include "BindlessProbeShared.h"
#include "origo/shader/Bindless.slangh"

using namespace OrigoBindless;

[[vk::push_constant]]
ConstantBuffer<BindlessProbeAbi::MeshWorkPush> config : register(b1, space1);

static const uint kFaces = 6;
static const uint kObjects = 2;
static const uint kRecordBytes = 16;
static const uint kWords = 4;

[shader("compute")]
[numthreads(1, 1, 1)]
void generateWork()
{
    let scene = ResolveRawBuffer(config.sceneIndex);
    let work = ResolveStructuredUavUniform<uint>(config.listIndex);
    let args = ResolveStructuredUavUniform<uint>(config.argumentIndex);
    const uint limit = min(min(config.capacity, config.groupLimit), kFaces * kObjects);
    uint requested = 0;
    // An unused prefix still describes a visible cube on empty input.
    for (uint object = 0; object < kObjects; ++object)
    {
        const bool selected = (config.mask & (1u << object)) != 0;
        const uint4 identity = scene.Load4(object * kRecordBytes);
        for (uint face = 0; face < kFaces; ++face)
        {
            if ((selected && requested < limit) || (config.mask == 0 && object == 0))
            {
                const uint base = (selected ? requested : face) * kWords;
                work[base] = identity.x;
                work[base + 1] = face;
                work[base + 2] = identity.z;
                work[base + 3] = identity.w;
            }
            if (selected)
                requested++;
        }
    }
    const uint effective = min(requested, limit);
    args[0] = requested;
    args[1] = effective;
    args[2] = requested - effective;
    args[3] = requested > effective ? 1 : 0;
    // Deliberately independent of the next three words. A fixed command ignores this word.
    args[4] = config.countWord;
    args[5] = effective;
    args[6] = 1;
    args[7] = 1;
}

struct Vertex
{
    float4 position : SV_Position;
    float4 color : COLOR0;
};

[shader("mesh")]
[numthreads(1, 1, 1)]
[outputtopology("triangle")]
void emitMesh(uint3 group: SV_GroupID, out vertices Vertex verts[8], out indices uint3 tris[4])
{
    const bool markers = config.marker != 0;
    SetMeshOutputCounts(markers ? 8 : 4, markers ? 4 : 2);
    let scene = ResolveRawBuffer(config.sceneIndex);
    let work = ResolveRawBuffer(config.listIndex);
    const uint4 item = work.Load4(group.x * kRecordBytes);
    const uint index = item.x == scene.Load(0) ? 0 : 1;
    const uint4 identity = scene.Load4(index * kRecordBytes);
    const bool valid = all(item.xzw == identity.xzw) && item.y < kFaces;
    const uint face = valid ? item.y : 0;
    const uint base = kObjects + (index * kFaces + face) * 4;
    for (uint i = 0; i < 4; ++i)
    {
        const float4 position = asfloat(scene.Load4((base + i) * kRecordBytes));
        verts[i].position = valid ? position : float4(2, 2, 0, 1);
        verts[i].color = float4(1, 0, 0, 1);
    }
    tris[0] = uint3(0, 1, 2);
    tris[1] = uint3(0, 2, 3);
    // One pixel per group in the unused top row exposes even occluded face identities.
    if (markers)
    {
        static const float2 corners[4] = { float2(0, 0), float2(1, 0), float2(1, 1), float2(0, 1) };
        for (uint i = 0; i < 4; ++i)
        {
            const float2 pixel = corners[i] + float2(group.x, 0);
            verts[i + 4].position =
                float4(pixel * float2(2.0 / 64.0, -2.0 / 64.0) + float2(-1, 1), 0, 1);
            verts[i + 4].color =
                valid ? float4(item.x & 255, item.x >> 8, item.y, 255) / 255.0 : float4(1, 0, 1, 1);
        }
        tris[2] = uint3(4, 5, 6);
        tris[3] = uint3(4, 6, 7);
    }
}

[shader("fragment")]
float4 shade(Vertex vertex) : SV_Target0
{
    return vertex.color;
}
