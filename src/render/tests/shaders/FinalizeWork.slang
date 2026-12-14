#include "FixedWorkLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::FinalizeWorkIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(1, 1, 1)]
void finalizeWork()
{
    let counts =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkCounts>(indices.counts);
    let buckets = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkBucket>(indices.bucket);
    SceneAbi::WorkBucket bucket;
    bucket.requestedCount = counts[0].requestedCount;
    bucket.effectiveCount = min(bucket.requestedCount, indices.capacity);
    bucket.droppedCount = bucket.requestedCount - bucket.effectiveCount;
    bucket.overflow = bucket.droppedCount != 0 ? 1 : 0;
    buckets[0] = bucket;
}
