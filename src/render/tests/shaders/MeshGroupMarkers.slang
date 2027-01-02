#include "MeshProbeLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::MeshDrawIndices> draw : register(b1, space1);

static const uint kSide = 64;
static const uint kWords = 12;

struct MarkerVertex
{
    float4 position : SV_Position;
    nointerpolation uint word : TEXCOORD0;
};

MarkerVertex Place(float2 pixel, uint word)
{
    MarkerVertex result;
    result.position = float4(pixel * float2(2, -2) / float(kSide) + float2(-1, 1), 0, 1);
    result.word = word;
    return result;
}

// Each group owns one row, independent of the scene projection and depth test.
// Each triangle covers only the center of its own pixel, strictly inside all three edges.
[shader("mesh")]
[numthreads(SceneAbi::kMeshTrianglesPerGroup, 1, 1)]
[outputtopology("triangle")]
void emitMarkers(uint3 id: SV_GroupID, uint lane: SV_GroupIndex,
                 out vertices MarkerVertex vertices[kWords * 3],
                 out indices uint3 triangles[kWords])
{
    // Keep a single uniform output declaration. Invalid groups are clipped in full.
    SetMeshOutputCounts(kWords * 3, kWords);
    let g = id.x;
    let header =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::MeshDrawHeader>(draw.header)[0];
    let bucket =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkBucket>(draw.bucket)[0];
    bool valid = id.y == 0 && id.z == 0 && header.errorFlags == 0 &&
                 header.groupCount <= draw.groupCapacity && draw.groupCapacity <= kSide &&
                 g < header.groupCount && bucket.effectiveCount <= draw.capacity;
    SceneAbi::MeshGroup group = (SceneAbi::MeshGroup)0;
    if (valid)
    {
        group = OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::MeshGroup>(draw.groups)[g];
        valid = group.workIndex < bucket.effectiveCount;
    }
    if (lane < kWords)
    {
        SceneAbi::WorkItem item = (SceneAbi::WorkItem)0;
        if (valid)
        {
            item = OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkItem>(
                draw.items)[group.workIndex];
        }
        uint words[kWords] = { g + 1,
                               group.workIndex,
                               group.firstTriangleOffset,
                               group.triangleCount,
                               group.reservedZero,
                               item.instanceSlot,
                               item.sectionIndex,
                               item.instanceGeneration,
                               item.geometryGeneration,
                               header.groupCount,
                               header.serialLow,
                               header.serialHigh };
        let first = lane * 3;
        let origin = valid ? float2(lane, g) : float2(-2, -2);
        vertices[first] = Place(origin, words[lane]);
        vertices[first + 1] = Place(origin + float2(1, 0), words[lane]);
        vertices[first + 2] = Place(origin + float2(0.5, 1), words[lane]);
        triangles[lane] = uint3(first, first + 1, first + 2);
    }
}

[shader("fragment")]
float4 writeMarker(MarkerVertex vertex) : SV_Target0
{
    let word = vertex.word;
    return float4(uint4(word, word >> 8, word >> 16, word >> 24) & 255u) / 255.0;
}
