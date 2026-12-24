#include <origo/capture/WorkObservation.h>
#include <origo/core/Require.h>

#include <iostream>

namespace
{
    using namespace origo::capture;
    using origo::core::Require;
    constexpr WorkTarget kView{1, 2, 25, true};
    constexpr GraphId kGraph{1, 2, 3, 4, 5};
    constexpr WorkOffer kDetailed{kView, Decision::Granted, 3248};
    constexpr WorkDemand kReader{kView, 1, 3248};
    constexpr WorkDemand kBoth{kView, 2, 3248, 0, Companion::Required};
    constexpr std::array<WorkItem, 1> kOne{{{1, 2, 3, 4}}};

    void CheckAdmission()
    {
        for (auto reason : {Decision::NotLoaded, Decision::Locked, Decision::OverLimit,
                            Decision::Busy, Decision::Unsupported, Decision::AllocationFailed})
        {
            WorkObservation batch(kView);
            Require(batch.Check(kReader, kDetailed, 0) == Decision::Granted && !batch.Find(1) &&
                        batch.Request(kReader) == Decision::Granted &&
                        !batch.Seal({kView, reason, 3248}, 0) && batch.Find(1)->work == reason &&
                        !batch.Seal(kDetailed, 1) && !batch.Submitted(kGraph),
                    "preflight reserved resources or stale admission survived recheck");
        }
        WorkObservation batch(kView);
        auto request = kReader;
        request.target.run++;
        Require(batch.Request(request) == Decision::Granted, "request");
        request = kReader;
        request.target.capacity--;
        request.reader = 2;
        Require(batch.Request(request) == Decision::Granted, "capacity");
        request = kReader;
        request.target.frustumCulling = false;
        request.reader = 3;
        Require(batch.Request(request) == Decision::Granted &&
                    batch.Request({kView, 4, 3247}) == Decision::Granted &&
                    batch.Request({kView, 5, 3248, 1}) == Decision::Granted &&
                    batch.Request({kView, 6, 3248}) == Decision::Granted && batch.Cancel(6) &&
                    batch.Request({kView, 7, 3248, 0, Companion::None, false, false, false}) ==
                        Decision::Granted &&
                    batch.Request({kView, 8, 3248}) == Decision::Granted &&
                    batch.Request({kView, 9, 3248}) == Decision::Busy &&
                    batch.Request(kReader) == Decision::Conflict && batch.Seal(kDetailed, 1) &&
                    batch.Find(1)->work == Decision::WrongTarget &&
                    batch.Find(2)->work == Decision::Conflict &&
                    batch.Find(3)->work == Decision::Conflict &&
                    batch.Find(4)->work == Decision::OverLimit &&
                    batch.Find(5)->state == JobState::Expired &&
                    batch.Find(6)->state == JobState::Cancelled &&
                    batch.Find(7)->work == Decision::Locked &&
                    batch.Find(8)->state == JobState::Waiting,
                "reader constraints were shared");
    }

    void CheckReaders()
    {
        WorkObservation batch(kView);
        Require(batch.Request(kReader) == Decision::Granted &&
                    batch.Request(kBoth) == Decision::Granted &&
                    batch.Request({kView, 3, 3248, 7}) == Decision::Granted &&
                    batch.Request({kView, 4, 3248, 0, Companion::None, false, true}) ==
                        Decision::Granted &&
                    batch.Request({kView, 5, 3248, 8}) == Decision::Granted &&
                    batch.Seal(kDetailed, 0, Decision::Granted) && batch.NeedsCompanion() &&
                    batch.Refused(3) && !batch.Refused(9) && !batch.Submitted({1, 2, 9, 4, 5}) &&
                    !batch.Bound() && !batch.Submitted({1, 6, 3, 4, 5}) &&
                    batch.Submitted(kGraph, {9, 10, 12}) && !batch.Submitted(kGraph) &&
                    batch.SubmitCalls() == 2 && batch.Cancel(5) && !batch.Cancel(5),
                "submission retry");
        Require(!batch.Retire({9, 10, 12}, false) &&
                    !batch.Work({1, 2, 4, 3, 5}, WorkCounts{1, 1}, kOne, 6) &&
                    batch.Work(kGraph, WorkCounts{1, 1}, kOne, 7) &&
                    !batch.Work(kGraph, WorkCounts{1, 1}, kOne, 7) &&
                    batch.Find(1)->state == JobState::Complete &&
                    batch.Find(2)->state == JobState::Waiting &&
                    batch.Find(3)->state == JobState::Expired && !batch.Items(3) &&
                    batch.Find(5)->state == JobState::Cancelled && !batch.Items(5) &&
                    batch.Items(1)->data() == batch.Items(4)->data() && batch.Publish(4, false) &&
                    !batch.Publish(4, true) && batch.Find(4)->state == JobState::Failed &&
                    !batch.Retire({9, 10, 12}, false) && batch.Other(kGraph, false, 8) &&
                    !batch.Other(kGraph, true, 8) && batch.Find(2)->state == JobState::Failed &&
                    batch.Items(1)->front() == kOne.front() && !batch.Cancel(1),
                "late, unrelated or duplicate delivery changed a frozen result");
        Require(!batch.Retire({8, 10, 12}, false) && !batch.Retire({9, 9, 12}, false) &&
                    !batch.Retire({9, 10, 11}, false) && !batch.Retire({9, 10, 12}, true) &&
                    batch.Retire({9, 10, 12}, false) && !batch.Retire({9, 10, 12}, false) &&
                    batch.Items(1)->front() == kOne.front(),
                "early reuse or lost CPU result");
    }

    void CheckFallback()
    {
        WorkObservation upgrade(kView);
        Require(!upgrade.RejectWork(Decision::Busy) &&
                    upgrade.Request(kReader) == Decision::Granted &&
                    upgrade.Request(kBoth) == Decision::Granted &&
                    upgrade.Seal(kDetailed, 0, Decision::Granted) &&
                    !upgrade.RejectWork(Decision::Granted) &&
                    upgrade.RejectWork(Decision::AllocationFailed) &&
                    upgrade.Find(1)->state == JobState::Rejected &&
                    upgrade.Find(2)->state == JobState::Rejected &&
                    upgrade.Find(1)->work == Decision::AllocationFailed &&
                    upgrade.Find(2)->work == Decision::AllocationFailed &&
                    upgrade.Find(2)->companion == Decision::Cancelled &&
                    !upgrade.NeedsCompanion() && !upgrade.Submitted(kGraph) &&
                    !upgrade.RejectWork(Decision::Busy) && upgrade.State() == BatchState::Released,
                "Refused upgrade left a reader waiting for an unrecorded copy");
        for (auto reason : {Decision::Busy, Decision::AllocationFailed})
        {
            WorkObservation strict(kView);
            Require(strict.Request(kBoth) == Decision::Granted &&
                        !strict.Seal(kDetailed, 0, reason) && !strict.NeedsCompanion() &&
                        strict.Find(2)->companion == reason &&
                        strict.State() == BatchState::Released,
                    "orphaned upgrade");
            WorkObservation late(kView);
            Require(!late.RejectCompanion(reason) && late.Request(kBoth) == Decision::Granted &&
                        late.Seal(kDetailed, 0, Decision::Granted) &&
                        late.RequiresCompanionForWork() &&
                        !late.RejectCompanion(Decision::Granted) && late.RejectCompanion(reason) &&
                        !late.NeedsCompanion() && !late.RejectCompanion(reason) &&
                        late.Find(2)->state == JobState::Rejected &&
                        late.Find(2)->companion == reason && late.State() == BatchState::Released &&
                        !late.Submitted(kGraph),
                    "late refusal left a conditional reader bound");
            WorkObservation partial(kView);
            Require(partial.Request(kBoth) == Decision::Granted &&
                        partial.Request({kView, 3, 3248, 0, Companion::Required, true}) ==
                            Decision::Granted &&
                        partial.Request({kView, 4, 3248, 0, Companion::Optional}) ==
                            Decision::Granted &&
                        partial.Seal(kDetailed, 0, Decision::Granted) &&
                        !partial.RequiresCompanionForWork() && partial.RejectCompanion(reason) &&
                        !partial.NeedsCompanion() && partial.Submitted(kGraph) &&
                        partial.Work(kGraph, WorkCounts{}, {}, 1) &&
                        partial.Find(2)->state == JobState::Rejected && !partial.Items(2) &&
                        partial.Find(3)->state == JobState::Partial && partial.Items(3)->empty() &&
                        partial.Find(4)->state == JobState::Partial,
                    "partial investigation");
        }
    }

    void CheckWithdrawals()
    {
        WorkObservation cancelled(kView);
        Require(cancelled.Request(kBoth) == Decision::Granted && cancelled.Cancel(2) &&
                    !cancelled.Seal(kDetailed, 1, Decision::Granted) &&
                    !cancelled.NeedsCompanion() && cancelled.State() == BatchState::Released,
                "unclaimed reservation was retained");
        WorkObservation waiting(kView);
        Require(waiting.Request(kBoth) == Decision::Granted &&
                    waiting.Seal(kDetailed, 1, Decision::Granted) && waiting.Submitted(kGraph) &&
                    !waiting.RejectCompanion(Decision::Busy) && waiting.Cancel(2) &&
                    !waiting.Retire({5}, false) && waiting.Other(kGraph, true, 2) &&
                    !waiting.Retire({5}, false) &&
                    waiting.Work(kGraph, WorkCounts{1, 1}, kOne, 3) && waiting.Retire({5}, false) &&
                    !waiting.Items(2) && waiting.Find(2)->state == JobState::Cancelled,
                "last reader cancellation discarded a reliable delivery");
        WorkObservation malformed(kView);
        Require(
            malformed.Request(kReader) == Decision::Granted && malformed.Seal(kDetailed, 0) &&
                malformed.Submitted(kGraph) && malformed.Work(kGraph, WorkCounts{2, 2}, kOne, 1) &&
                malformed.Find(1)->state == JobState::Failed && !malformed.Items(1) &&
                !malformed.Work(kGraph, WorkCounts{1, 1}, kOne, 2) && malformed.Retire({5}, false),
            "truncated result was accepted or replaced");
    }

    void CheckDeliveryOrder()
    {
        using enum Decision;
        constexpr LastUse kCompleted{kGraph.point};
        for (bool workFirst : {true, false})
        {
            WorkObservation batch(kView);
            Require(batch.Request(kReader) == Granted && batch.Request(kBoth) == Granted &&
                        batch.Seal(kDetailed, 0, Granted) && batch.Submitted(kGraph),
                    "shared delivery setup");
            const auto& single = *batch.Find(kReader.reader);
            const auto& both = *batch.Find(kBoth.reader);
            Require(workFirst ? batch.Work(kGraph, std::nullopt, {}, 1)
                              : batch.Other(kGraph, false, 1),
                    "first delivery failed");
            Require(both.state == JobState::Waiting &&
                        (workFirst ? both.work == Failed : both.companion == Failed) &&
                        single.state == (workFirst ? JobState::Failed : JobState::Waiting) &&
                        !batch.Retire(kCompleted, false),
                    "first failure was hidden while waiting for the other delivery");
            batch.Isolate();
            Require(both.state == JobState::Failed && both.work == (workFirst ? Failed : Unknown) &&
                        both.companion == (workFirst ? Unknown : Failed) &&
                        single.state == JobState::Failed && single.work == both.work &&
                        !single.companion && !batch.Other(kGraph, true, 2) &&
                        !batch.Work(kGraph, WorkCounts{}, {}, 2) &&
                        !batch.Retire(kCompleted, false),
                    "isolation lost a known result or released an uncertain batch");
        }

        WorkObservation late(kView);
        auto expiring = kBoth;
        expiring.deadline = 2;
        Require(late.Request(expiring) == Granted && late.Seal(kDetailed, 0, Granted) &&
                    late.Submitted(kGraph) && late.Work(kGraph, std::nullopt, {}, 1),
                "late companion setup");
        const auto& job = *late.Find(expiring.reader);
        late.Expire(expiring.deadline);
        Require(job.state == JobState::Expired && job.work == Failed && job.companion == Expired &&
                    !late.Retire(kCompleted, false) && late.Other(kGraph, true, 3) &&
                    job.state == JobState::Expired && job.work == Failed &&
                    job.companion == Expired && late.Retire(kCompleted, false) &&
                    !late.Retire(kCompleted, false),
                "expiry or late delivery rewrote the failure or retired the batch twice");
    }

    void CheckFaults()
    {
        for (bool unknown : {false, true})
        {
            WorkObservation batch(kView);
            Require(batch.Request(kBoth) == Decision::Granted &&
                        batch.Seal(kDetailed, 0, Decision::Granted),
                    "reservation");
            batch.Abort(true);
            Require(batch.State() == BatchState::Cancelling && batch.NeedsCompanion() &&
                        !batch.Submitted(kGraph) && !batch.Work(kGraph, WorkCounts{}, {}, 1) &&
                        !batch.Retire({5}, false) && !batch.Bound(),
                    "image return became a submission");
            if (unknown)
            {
                batch.Isolate();
            }
            batch.Cancelled();
            Require(batch.State() == (unknown ? BatchState::Isolated : BatchState::Released) &&
                        batch.NeedsCompanion() == unknown,
                    "pending cancellation lost ownership");
        }
        WorkObservation fault(kView);
        Require(fault.Request(kBoth) == Decision::Granted &&
                    fault.Seal(kDetailed, 0, Decision::Granted) && fault.Submitted(kGraph),
                "fault setup");
        fault.Isolate();
        Require(fault.Find(2)->work == Decision::Unknown &&
                    fault.Find(2)->companion == Decision::Unknown && !fault.Retire({5}, false) &&
                    !fault.Other(kGraph, true, 2) && fault.State() == BatchState::Isolated,
                "unknown work was recycled");
    }
}

int main()
try
{
    CheckAdmission();
    CheckReaders();
    CheckFallback();
    CheckWithdrawals();
    CheckDeliveryOrder();
    CheckFaults();
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
