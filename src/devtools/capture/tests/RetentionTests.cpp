#include <origo/capture/EvidenceIndex.h>
#include <origo/core/Require.h>

#include <array>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace origo::capture;
    using origo::core::Require;
    constexpr IndexBudget kLive{1, 2, 4096, 1, 2, 2 * sizeof(WorkItem)};
    constexpr RetentionBudget kRetention{1, 2, 3, 2, 4096};
    constexpr TimingSource kClock{1, 2, 3, 2};

    Submission Scene(uint64_t op)
    {
        Submission row{
            {{7, op, op + 1, op + 2, op + 3}, kClock}, 9, Publication{1, op, 4}, Delivery::Pending};
        row.skipped = AcquireSkip::NotReady;
        return row;
    }

    SnapshotReader CheckOrder(bool timingFirst, bool beforeEviction)
    {
        EvidenceIndex index(7, kLive, kRetention);
        auto a = Scene(436);
        auto b = Scene(440);
        const auto id = a.primary.id;
        Require(index.Append(a) && index.SetProfile(id, ProfileSummary{1, 8, 5, 7, 4, true}),
                "publish");
        const auto held = index.Hold(id, {1, 1});
        Require(held && index.Hold(id).failure == RetentionFailure::Busy, "hold credit");
        std::array<WorkItem, 2> items{{{1, 2, 3, 4}, {2, 3, 4, 5}}};
        const auto timing = [&] { return a.DeliverTiming(id, kClock, 0.0) && index.Update(a); };
        const auto work = [&]
        {
            return a.DeliverWork(*a.publication, id.point, WorkCounts{25, 2}) &&
                   index.Update(a, std::span{items});
        };
        Require(timingFirst ? timing() : work(), "first delivery");
        auto first = index.Freeze(held.key);
        Require(first && first->row.submission == a && first->row.profile &&
                    !first->row.submission.output && first->items.size() == (timingFirst ? 0u : 1u),
                "first deadline");
        const auto original = first->row.submission;
        const auto next = [&] { return timingFirst ? work() : timing(); };
        if (beforeEviction)
        {
            Require(next(), "delivery before eviction");
        }
        Require(index.Append(b) && !index.Find(id) && index.Find(b.primary.id),
                "live retention leaked");
        if (!beforeEviction)
        {
            Require(next(), "delivery after eviction");
        }
        Require(!index.Update(a), "duplicate accepted");
        items[1] = {};
        auto latest = index.Freeze(held.key);
        Require(latest && first->cutoff < latest->cutoff && first->row.submission == original &&
                    !first->row.submission.output && latest->row.submission == a && !a.Pending() &&
                    latest->items.size() == 1 && latest->items[0].instanceSlot == 2 &&
                    !index.Find(id),
                "cutoffs or payload crossed");
        Require(timingFirst || first->items.data() == latest->items.data(),
                "duplicate payload block");
        Require(index.Freeze(held.key).Failure() == RetentionFailure::Busy, "version budget");
        const auto usage = index.Retained();
        auto other = latest.Share();
        Require(other && other->items.data() == latest->items.data() &&
                    index.Retained().activeBytes == usage.activeBytes &&
                    index.Retained().readers == 3 && !other.Share(),
                "reader or byte budget");
        auto wrong = held.key;
        ++wrong.run;
        Require(!index.Release(wrong) && !index.Freeze(wrong) && index.Release(held.key) &&
                    !index.Release(held.key) && !index.Freeze(held.key),
                "stale hold");
        first = {};
        latest = {};
        Require(index.Retained().readers == 1 && index.Retained().versions == 1 &&
                    index.Retained().activeBytes && other->items[0].instanceSlot == 2,
                "premature credit return");
        return other;
    }

    void CheckRetainedDelivery()
    {
        EvidenceIndex index(7, kLive, kRetention);
        auto a = Scene(436);
        const auto id = a.primary.id;
        const std::array<WorkItem, 1> items{{{1, 2, 3, 4}}};
        Require(index.Append(a) && a.DeliverWork(*a.publication, id.point, WorkCounts{25, 1}) &&
                    index.Update(a, std::span{items}),
                "ready Work");
        const auto hold = index.Hold(id, {0, 2});
        Require(hold && index.Append(Scene(440)), "evict selected execution");
        auto before = index.Freeze(hold.key);
        const auto start = index.Head();
        Require(before && !before->row.profile && before->items[0] == items[0] &&
                    index.SetProfile(id, ProfileSummary{2, 8, 1, 2, 3, true}),
                "late summary");
        index.ProfileThrough(2, 11);
        auto after = index.Freeze(hold.key);
        std::array<IndexChange, 1> changes{};
        Require(after && !before->row.profile && after->row.profile && after->profileCutoff == 11 &&
                    index.Changes(start, changes).written == 1 &&
                    changes[0].kind == ChangeKind::HeldUpdate && !index.Find(id) &&
                    before->items.data() == after->items.data() && index.Release(hold.key),
                "retained delivery crossed cutoffs");
        auto other = after.Share();
        before = {};
        after = {};
        Require(index.Retained().activeBytes &&
                    index.Hold(Scene(440).primary.id).failure == RetentionFailure::Busy,
                "reused payload with a surviving reader");
        other = {};
        Require(!index.Retained().activeBytes && index.Hold(Scene(440).primary.id),
                "last reader did not return the payload");
    }

    SnapshotReader CheckSceneEvidence()
    {
        auto live = kLive;
        live.sceneBytes = sizeof(SceneEvidence);
        auto retention = kRetention;
        retention.bytes += (retention.holds + retention.versions) * sizeof(SceneEvidence);
        auto a = Scene(436);
        const auto id = a.primary.id;
        SceneEvidence sample{id, *a.publication};
        sample.target = ResourceTarget::CountsAroundAppend;
        sample.resource = Delivery::Pending;
        EvidenceIndex disabled(7, kLive, kRetention);
        Require(!disabled.Append(a, &sample) && !disabled.Find(id),
                "Disabled scene storage admitted data");
        EvidenceIndex index(7, live, retention);
        Require(index.Usage().reservedSceneBytes == sizeof(SceneEvidence),
                "Missing live scene charge");
        --live.sceneBytes;
        try
        {
            EvidenceIndex shortBudget(7, live, retention);
            throw std::runtime_error("Accepted a short scene budget");
        }
        catch (const std::length_error&)
        {
        }
        ++sample.primary.point;
        Require(!index.Append(a, &sample), "Wrong point attached evidence");
        sample.primary = id;
        Require(index.Append(a, &sample), "Scene admission failed");
        const auto key = index.Hold(id).key;
        auto early = index.Freeze(key);
        Require(early && early->scene && index.Append(Scene(440)) && !index.Find(id) &&
                    !index.Scene(Scene(440).primary.id),
                "Live ring leaked a sample");
        SceneResults partial{};
        partial.before = HeaderSample{1, 2, 3, {}};
        Require(a.DeliverWork(*a.publication, id.point, WorkCounts{1, 1}) &&
                    index.Update(a, {}, &partial) && !index.Update(a, {}, &partial),
                "Duplicate or lost held delivery");
        auto late = index.Freeze(key);
        Require(late && index.Release(key) && late->scene &&
                    late->scene->resource == Delivery::Failed && !late->scene->results.before &&
                    early->scene->resource == Delivery::Pending && !early->scene->results.before,
                "Partial copy published or changed an older cutoff");
        auto shared = late.Share();
        Require(shared && shared->scene == late->scene &&
                    index.Retained().activeBytes <= index.Retained().reservedBytes,
                "Invalid scene retention charge");
        return shared;
    }

    void CheckLimits()
    {
        EvidenceIndex index(7, kLive, kRetention);
        auto a = Scene(436);
        const auto id = a.primary.id;
        Require(!index.Hold(id) && index.Append(a) &&
                    index.Hold(id, {0, 3}).failure == RetentionFailure::TooLarge,
                "invalid hold accepted");
        const auto held = index.Hold(id);
        auto one = index.Freeze(held.key);
        auto two = one.Share();
        Require(held && one && two && index.Release(held.key), "share");
        one = {};
        Require(index.Retained().activeBytes != 0, "reader lost quota");
        two = {};
        const auto use = index.Retained();
        Require(!use.readers && !use.versions && !use.holds && !use.activeBytes &&
                    use.peakBytes <= use.reservedBytes,
                "leaked quota");
        const auto next = index.Hold(id);
        Require(next && !index.Freeze(held.key) && index.Release(next.key), "slot alias");
        auto exact = kRetention;
        exact.bytes = use.reservedBytes;
        EvidenceIndex fits(7, kLive, exact);
        for (bool overflow : {false, true})
        {
            auto small = exact;
            if (overflow)
            {
                small.holds = SIZE_MAX;
            }
            else
            {
                --small.bytes;
            }
            try
            {
                EvidenceIndex invalid(7, kLive, small);
                throw std::runtime_error("budget accepted");
            }
            catch (const std::length_error&)
            {
            }
        }
    }
}

int main()
{
    try
    {
        CheckLimits();
        const auto sceneReader = CheckSceneEvidence();
        Require(sceneReader->scene->primary == Scene(436).primary.id,
                "Scene projection borrowed the host");
        CheckRetainedDelivery();
        for (bool timing : {false, true})
        {
            for (bool early : {false, true})
            {
                auto survivor = CheckOrder(timing, early);
                Require(survivor->items[0].instanceSlot == 2 &&
                            survivor->row.submission.primary.nanoseconds == 0,
                        "reader borrowed from destroyed host");
            }
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
