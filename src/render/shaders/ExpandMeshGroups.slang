#include "MeshWork.slangh"

[[vk::binding(0, 1)]]
ConstantBuffer<SceneAbi::SceneViewConstants> view : register(b0, space1);
[[vk::push_constant]]
ConstantBuffer<SceneAbi::ExpandMeshIndices> indices : register(b1, space1);

static const uint kInvalidSection = 1;
static const uint kReservationFailed = 2;

// Even a duplicated input cannot wrap the counter or take a partial reservation.
bool ReserveGroups(uint count, out uint first)
{
    first = 0;
    if (count > indices.groupCapacity)
    {
        return false;
    }
    let counter =
        OrigoBindless::ResolveStructuredUavUniform<SceneAbi::MeshDrawHeader>(indices.counter);
    InterlockedAdd(counter[0].groupCount, 0, first);
    while (first <= indices.groupCapacity - count)
    {
        uint previous;
        InterlockedCompareExchange(counter[0].groupCount, first, first + count, previous);
        if (previous == first)
        {
            return true;
        }
        first = previous;
    }
    return false;
}

[shader("compute")]
[numthreads(SceneAbi::kWorkGroupSize, 1, 1)]
void expandMeshGroups(uint3 thread: SV_DispatchThreadID)
{
    let i = thread.x;
    if (i >= indices.capacity)
    {
        return;
    }
    let bucket =
        OrigoBindless::ResolveStructuredBufferUniform<SceneAbi::WorkBucket>(indices.bucket);
    if (i >= bucket[0].effectiveCount)
    {
        return;
    }
    let counter =
        OrigoBindless::ResolveStructuredUavUniform<SceneAbi::MeshDrawHeader>(indices.counter);
    let storage = OrigoBindless::ResolveRawBuffer(indices.geometryData);
    SceneAbi::WorkItem item;
    SceneAbi::InstanceRecord instance;
    ResolvedGeometry geometry;
    uint2 section;
    if (!LoadMeshSection(view, indices.items, indices.bucket, indices.capacity, i, storage, item,
                         instance, geometry, section))
    {
        InterlockedOr(counter[0].errorFlags, kInvalidSection);
        return;
    }
    let count = 1 + (section.y - 1) / SceneAbi::kMeshTrianglesPerGroup;
    uint first;
    if (!ReserveGroups(count, first))
    {
        InterlockedOr(counter[0].errorFlags, kReservationFailed);
        return;
    }
    let groups = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::MeshGroup>(indices.groups);
    for (uint local = 0; local < count; ++local)
    {
        let offset = local * SceneAbi::kMeshTrianglesPerGroup;
        SceneAbi::MeshGroup group;
        group.workIndex = i;
        group.firstTriangleOffset = offset;
        group.triangleCount = min(SceneAbi::kMeshTrianglesPerGroup, section.y - offset);
        group.reservedZero = 0;
        groups[first + local] = group;
    }
}
