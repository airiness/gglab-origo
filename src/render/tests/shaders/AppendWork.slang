#include "FixedWorkLayout.h"
#include "../../shaders/AppendWork.slangh"

uint encodeDecision(WorkDecision decision)
{
    switch (decision)
    {
    case WorkDecision.Empty:
        return SceneTestAbi::kWorkEmpty;
    case WorkDecision.Disabled:
        return SceneTestAbi::kWorkDisabled;
    case WorkDecision.Invalid:
        return SceneTestAbi::kWorkInvalid;
    case WorkDecision.Culled:
        return SceneTestAbi::kWorkCulled;
    case WorkDecision.Passed:
        return SceneTestAbi::kWorkPassed;
    case WorkDecision.Fallback:
        return SceneTestAbi::kWorkFallback;
    }
    return SceneTestAbi::kWorkUnwritten;
}

[shader("compute")]
[numthreads(SceneAbi::kTableGroupSize, 1, 1)]
void appendWork(uint3 thread: SV_DispatchThreadID)
{
    SceneAbi::InstanceRecord instance;
    if (!beginWork(thread.x, instance))
    {
        return;
    }
    // Corrupt only the local input to exercise the real range check.
    if (thread.x == indices.inspectionParameter)
    {
        instance.geometrySlot = view.scene.geometryCapacity;
    }
    Reservation reservation;
    let decision = reserveWork(thread.x, instance, reservation);
    SceneTestAbi::WorkReservation record;
    record.decision = encodeDecision(decision);
    record.reservationBase = reservation.base;
    record.requestedSections = reservation.requested;
    record.writtenSections = reservation.written;
    let records = OrigoBindless::ResolveStructuredUavUniform<SceneTestAbi::WorkReservation>(
        indices.instanceData);
    records[thread.x] = record;
}
