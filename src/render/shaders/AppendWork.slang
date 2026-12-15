#include "AppendWork.slangh"

[[vk::push_constant]]
ConstantBuffer<SceneAbi::AppendWorkIndices> indices : register(b1, space1);

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void appendWork(uint3 thread: SV_DispatchThreadID)
{
    SceneAbi::InstanceRecord instance;
    if (beginWork(indices, thread.x, instance))
    {
        Reservation reservation;
        reserveWork(indices, thread.x, instance, reservation);
    }
}
