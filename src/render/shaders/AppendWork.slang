#include "AppendWork.slangh"

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void appendWork(uint3 thread: SV_DispatchThreadID)
{
    SceneAbi::InstanceRecord instance;
    if (beginWork(thread.x, instance))
    {
        Reservation reservation;
        reserveWork(thread.x, instance, reservation);
    }
}
