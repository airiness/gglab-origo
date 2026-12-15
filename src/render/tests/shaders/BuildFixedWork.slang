#include "FixedWorkLayout.h"
#include "../../shaders/BuildFixedWork.slangh"

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void buildFixedWork(uint3 thread: SV_DispatchThreadID)
{
#if defined(ORIGO_FRUSTUM_TOP_FIRST)
    WriteFixedWork(thread.x, true);
#elif defined(ORIGO_FRUSTUM_FALLBACKS_ONLY)
    // Replay the same fixed intervals with only fallback instances present.
    WriteFixedWork(thread.x, false, true);
#else
    WriteFixedWork(thread.x);
#endif
}
