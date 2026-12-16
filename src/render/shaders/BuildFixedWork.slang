#include "BuildFixedWork.slangh"

[shader("compute")]
[numthreads(SceneAbi::kWorkGroupSize, 1, 1)]
void buildFixedWork(uint3 thread: SV_DispatchThreadID)
{
    WriteFixedWork(thread.x);
}
