#include "SceneLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::binding(0, 1)]]
ConstantBuffer<SceneAbi::SceneViewConstants> view : register(b0, space1);
[[vk::push_constant]]
ConstantBuffer<SceneAbi::FinalizeMeshIndices> indices : register(b1, space1);

static const uint kInvalidGeneration = 4;
static const uint kInvalidGroupCount = 8;

[shader("compute")]
[numthreads(1, 1, 1)]
void finalizeMeshDraw()
{
    let counts =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkCounts>(indices.counts)[0];
    let bucket =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkBucket>(indices.bucket)[0];
    let generated =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::MeshDrawHeader>(indices.counter)[0];
    var errors = generated.errorFlags;
    let effective = min(counts.requestedCount, indices.capacity);
    if (counts.invalidInputs != 0 || counts.requestedCount > view.scene.materialMapCapacity ||
        bucket.requestedCount != counts.requestedCount || bucket.effectiveCount != effective ||
        bucket.droppedCount != counts.requestedCount - effective ||
        bucket.overflow != (effective < counts.requestedCount ? 1u : 0u))
    {
        errors |= kInvalidGeneration;
    }
    if (generated.groupCount > indices.groupCapacity || generated.groupCount < effective ||
        (effective == 0 && generated.groupCount != 0))
    {
        errors |= kInvalidGroupCount;
    }
    let count = errors == 0 ? generated.groupCount : 0u;
    let header =
        OrigoBindless::ResolveStructuredUavUniform<SceneAbi::MeshDrawHeader>(indices.header);
    SceneAbi::MeshDrawHeader result;
    result.groupCount = count;
    result.errorFlags = errors;
    result.serialLow = view.scene.serialLow;
    result.serialHigh = view.scene.serialHigh;
    header[0] = result;
    let args = OrigoBindless::ResolveStructuredUavUniform<uint>(indices.arguments);
    args[0] = min(count, SceneAbi::kMeshRowWidth);
    args[1] = count == 0 ? 1u : 1u + (count - 1u) / SceneAbi::kMeshRowWidth;
    args[2] = 1;
}
