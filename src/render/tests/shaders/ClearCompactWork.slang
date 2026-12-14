#include "FixedWorkLayout.h"
#include "origo/shader/Bindless.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::ClearCompactIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void clearCompactWork(uint3 thread: SV_DispatchThreadID)
{
    if (thread.x >= indices.capacity)
    {
        return;
    }
    let items = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkItem>(indices.items);
    items[thread.x] = (SceneAbi::WorkItem)0;
    if (thread.x == 0)
    {
        let counts =
            OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkCounts>(indices.counts);
        let diagnostics = OrigoBindless::ResolveStructuredUavUniform<SceneAbi::WorkDiagnostics>(
            indices.diagnostics);
        counts[0] = (SceneAbi::WorkCounts)0;
        diagnostics[0] = (SceneAbi::WorkDiagnostics)0;
    }
}
