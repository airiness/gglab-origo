#include <origo/capture/EvidenceIndex.h>
#include <origo/core/Require.h>

#include <array>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace origo::capture;
    using origo::core::Require;
    constexpr uint64_t kRun = 37;
    constexpr TimingSource kTimer{7, 1, 2, 2};
    constexpr IndexBudget kBudget{2, 4, 4096, 1, 2, 2 * sizeof(WorkItem)};

    Submission Scene(uint64_t op)
    {
        const GraphId id{kRun, op, op + 1, op + 2, op + 3};
        return {{id, kTimer}, op, Publication{23, op, 9}, Delivery::Pending};
    }

    void CheckOrder()
    {
        EvidenceIndex index(kRun, kBudget);
        auto a = Scene(436), b = Scene(440);
        const auto start = index.Head();
        Require(index.Append(a) && index.Append(b), "failed to append scene");
        const auto cutoff = index.Head();
        std::array<IndexChange, 1> change{};
        auto page = index.Changes(start, change);
        Require(page.next.position == 1 && page.cutoff == cutoff && page.more &&
                    change.front().operation == 436,
                "missing first page");
        std::array<IndexedEvidence, 2> rows{};
        auto scan = index.Browse({cutoff}, std::span{rows}.first(1));
        Require(scan.written == 1 && scan.more && rows[0].submission.primary.id == a.primary.id,
                "wrong first execution");
        scan = index.Browse(scan.next, rows);
        Require(scan.written == 1 && !scan.more && rows[0].submission == b,
                "missing next execution");
        Require(b.DeliverTiming(b.primary.id, kTimer, 4.0) && index.Update(b),
                "missing 440 timing");
        const auto beforeLate = index.Head();
        Require(a.DeliverTiming(a.primary.id, kTimer, 0.0) && index.Update(a) && !index.Update(a),
                "duplicate or missing delivery");
        Require(index.Browse(scan.next, rows).status == PageStatus::Stale, "torn summary page");
        page = index.Changes(page.next, change, cutoff);
        Require(!page.more && page.next == cutoff && change[0].operation == 440,
                "late result leaked into previous cutoff");
        page = index.Changes(beforeLate, change);
        Require(page.written == 1 && !page.more && change[0].operation == 436 &&
                    change[0].kind == ChangeKind::Updated && page.next == index.Head(),
                "late update not published exactly once");
        const auto head = index.Head();
        const auto read = index.Browse({head}, rows);
        Require(read.written == 2 && !read.more && rows[0].submission.primary.nanoseconds == 0 &&
                    rows[1].submission.primary.nanoseconds == 4 &&
                    rows[1].submission.primary.id.operation == 440 && index.Head() == head,
                "query displaced history or invented timing");
        auto range = index.Head({437, 440});
        Require(index.Browse({range}, rows).written == 1 &&
                    rows[0].submission.primary.id.operation == 440 &&
                    index.Changes(start, change, range).status == PageStatus::Stale,
                "cursor crossed filters");
        range.position = 1;
        page = index.Changes(range, change);
        Require(page.written == 1 && change[0].operation == 440 && page.more,
                "filtered first page");
        page = index.Changes(page.next, change, page.cutoff);
        Require(page.written == 1 && change[0].operation == 440 &&
                    change[0].kind == ChangeKind::Updated && page.next.position == head.position &&
                    !page.more,
                "filtered cursor did not advance");
        auto foreign = a;
        ++foreign.primary.id.run;
        auto wrong = head;
        ++wrong.run;
        Require(!index.Append(foreign) && !index.Update(foreign) &&
                    !index.Find(foreign.primary.id) &&
                    index.Changes(wrong, change).status == PageStatus::Stale &&
                    index.Browse({wrong}, rows).status == PageStatus::Stale,
                "foreign run accepted");
        auto forged = a;
        forged.primary.nanoseconds = 100;
        Require(!index.Update(forged) && !index.Append(b) && index.Head() == head,
                "settled value rewritten");
        Require(index.Append(Scene(450)) && !index.Update(a) && !index.Find(a.primary.id) &&
                    index.Find(b.primary.id) &&
                    index.Changes(start, change).status == PageStatus::Gap,
                "late update changed eviction order or hid lost changes");
        std::array<IndexChange, 2> events{};
        page = index.Changes(head, events);
        Require(page.written == 2 && events[0].kind == ChangeKind::Evicted &&
                    events[0].operation == 436 && events[1].operation == 450 &&
                    page.next == index.Head(),
                "lost eviction");
        const auto recovered = index.Browse({index.Head()}, rows);
        Require(recovered.written == 2 && recovered.evictedThrough == 436 &&
                    rows[0].submission.primary.id == b.primary.id &&
                    rows[1].submission.primary.id.operation == 450 && index.Usage().evicted == 1,
                "current page did not recover after a gap");
        const auto resumed = recovered.next.cutoff;
        Require(b.DeliverWork(*b.publication, b.primary.id.point, {}) && index.Update(b),
                "late Work failed after recovery");
        page = index.Changes(resumed, change);
        Require(page.written == 1 && change[0].operation == 440 &&
                    change[0].kind == ChangeKind::Updated && !page.more &&
                    index.Changes(page.next, change).written == 0,
                "failed to resume from recovery cutoff");
    }

    void CheckProjection()
    {
        EvidenceIndex index(kRun, kBudget);
        auto a = Scene(436);
        auto wrong = a.primary.id;
        ++wrong.submission;
        const ProfileSummary source{1, 15, 4, 3, 2, true};
        Require(index.Append(a) && !index.SetProfile(wrong, source) &&
                    index.SetProfile(a.primary.id, source),
                "wrong source identity");
        const auto cutoff = index.Head({440, 450});
        auto stale = source;
        --stale.position;
        Require(index.SetProfile(a.primary.id, source) && !index.SetProfile(a.primary.id, stale) &&
                    index.Head().position == cutoff.position,
                "source position replayed");
        index.ProfileGap();
        std::array<IndexChange, 1> changes{};
        const auto page = index.Changes(cutoff, changes);
        Require(page.written == 1 && changes[0].kind == ChangeKind::ProfileGap &&
                    !index.Find(a.primary.id)->profile && index.Find(a.primary.id)->submission == a,
                "source gap hidden by filter or primary lost");
    }

    void CheckRanges()
    {
        EvidenceIndex index(kRun, kBudget);
        auto a = Scene(16), b = Scene(20), c = Scene(24), d = Scene(28);
        std::array<WorkItem, 2> keys{{{7, 1, 4, 2}, {3, 2, 5, 3}}};
        const auto deliver = [&](Submission& row, uint32_t count)
        { return row.DeliverWork(*row.publication, row.primary.id.point, WorkCounts{25, count}); };
        Require(index.Append(a) && deliver(a, 2) && index.Update(a, std::span{keys}),
                "work not indexed");
        std::array<WorkItem, 1> out{};
        keys[1].instanceSlot = 0;
        Require(index.ReadWork(a.primary.id, 1, out) == 1 && out[0].instanceSlot == 3 &&
                    index.ReadWork(a.primary.id, 2, out) == 0 &&
                    !index.ReadWork(a.primary.id, SIZE_MAX, out),
                "borrowed producer list or wrong slice");
        Require(index.Append(b) && deliver(b, 1) && !index.Update(b, std::span{keys}) &&
                    index.Update(b, std::span{keys}.first(1)) &&
                    !index.ReadWork(a.primary.id, 0, out) &&
                    index.Find(a.primary.id)->payload == PayloadState::Expired &&
                    index.Find(a.primary.id)->submission.counts->effective == 2 &&
                    index.ReadWork(b.primary.id, 0, out) == 1 && out[0] == keys[0],
                "payload reuse aliased an older summary");
        Require(index.Append(c) && deliver(c, 0) && index.Update(c, std::span<const WorkItem>{}) &&
                    index.ReadWork(c.primary.id, 0, out) == 0 &&
                    index.ReadWork(b.primary.id, 0, out) == 1,
                "empty prefix confused with unavailable work");
        Require(index.Append(d) && deliver(d, 3) && index.Update(d, std::span{keys}) &&
                    index.Find(d.primary.id)->payload == PayloadState::TooLarge &&
                    !index.ReadWork(d.primary.id, 0, out) && index.Usage().payloadRejected == 1 &&
                    index.Usage().payloadBytes == 0 &&
                    index.Usage().peakPayloadBytes == sizeof(keys),
                "oversized array truncated or mischarged");
        auto late = Scene(32), newer = Scene(36);
        Require(index.Append(late) && index.Append(newer) && deliver(newer, 2) &&
                    index.Update(newer, std::span{keys}) && deliver(late, 2) &&
                    index.Update(late, std::span{keys}) &&
                    index.Find(late.primary.id)->payload == PayloadState::Expired &&
                    index.ReadWork(newer.primary.id, 0, out) == 1,
                "late delivery displaced newer payload");
    }

    void CheckBudget()
    {
        const auto fits = [](IndexBudget budget)
        {
            try
            {
                EvidenceIndex index(kRun, budget);
                return true;
            }
            catch (const std::length_error&)
            {
                return false;
            }
        };
        auto exact = kBudget;
        exact.summaryBytes = EvidenceIndex(kRun, exact).Usage().reservedSummaryBytes;
        Require(fits(exact), "exact budget refused");
        auto small = exact;
        --small.summaryBytes;
        Require(!fits(small), "metadata not charged");
        small = exact;
        --small.payloadBytes;
        Require(!fits(small), "array not charged");
        small = exact;
        small.itemsPerSlot = SIZE_MAX;
        Require(!fits(small), "payload overflow");
        small = exact;
        small.records = SIZE_MAX;
        Require(!fits(small), "summary overflow");
    }
}

int main()
{
    try
    {
        CheckOrder();
        CheckProjection();
        CheckRanges();
        CheckBudget();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
