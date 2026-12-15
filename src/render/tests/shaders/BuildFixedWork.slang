#include "FixedWorkLayout.h"
#include "../../shaders/BuildFixedWork.slangh"

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void buildFixedWork(uint3 thread: SV_DispatchThreadID)
{
#if defined(ORIGO_FRUSTUM_TOP_FIRST) || defined(ORIGO_FRUSTUM_FALLBACKS_ONLY)
    SceneAbi::InstanceRecord instance;
    SceneAbi::GeometryRecord geometry;
    if (!ReadFixedWork(thread.x, instance, geometry))
    {
        return;
    }
#if defined(ORIGO_FRUSTUM_TOP_FIRST)
    static const uint order[5] = { 1, 0, 2, 3, 4 };
    let decision = ObjectFrustum::TestPlanes(view.worldToClip, instance.objectToWorld,
                                             geometry.boundsMin.xyz, geometry.boundsMax.xyz, order);
    if (decision == ObjectFrustum::Decision.Reject)
#else
    // Replay the same fixed intervals with only fallback instances present.
    let decision = ObjectFrustum::Test(view.worldToClip, instance.objectToWorld,
                                       geometry.boundsMin.xyz, geometry.boundsMax.xyz);
    if (decision != ObjectFrustum::Decision.Fallback)
#endif
    {
        return;
    }
    EmitFixedWork(thread.x, instance, geometry);
#else
    WriteFixedWork(thread.x);
#endif
}
