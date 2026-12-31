#include "SceneLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearMeshIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kWorkGroupSize, 1, 1)]
void clearMeshGroups(uint3 thread: SV_DispatchThreadID)
{
    if (thread.x < indices.groupCapacity)
    {
        let groups =
            OrigoBindless::ResolveStructuredUavUniform<SceneAbi::MeshGroup>(indices.groups);
        groups[thread.x] = (SceneAbi::MeshGroup)0;
    }
    if (thread.x == 0)
    {
        let counter =
            OrigoBindless::ResolveStructuredUavUniform<SceneAbi::MeshDrawHeader>(indices.counter);
        counter[0] = (SceneAbi::MeshDrawHeader)0;
    }
}
