#include "../Archive.h"

#include <origo/capture/EvidenceIndex.h>
#include <origo/capture/WorkObservation.h>
#include <origo/core/Require.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string_view>

namespace
{
    using namespace origo::capture;
    using origo::core::Require;
    using Clock = std::chrono::steady_clock;
    using Json = nlohmann::json;

    // Fixed CPU trace. Each publication has 25 effective keys and two updates
    // at most. Request one page or selection every 16 publications.
    constexpr uint64_t kRun = 1;
    constexpr uint32_t kItems = 25;
    constexpr size_t kPeriod = 16;
    constexpr size_t kRows = 4 * kPeriod;
    constexpr size_t kOperations = 1024 * kRows;
    constexpr size_t kDetailedBytes = 3248;
    constexpr size_t kStorageLimit = 1 << 20;
    constexpr IndexBudget kLive{kRows, 4 * kRows, kStorageLimit,
                                kRows, kItems,    kRows * kItems * sizeof(WorkItem)};
    constexpr RetentionBudget kRetention{3, 2, 2, kItems, kStorageLimit};
    constexpr auto kPrefix = []
    {
        std::array<WorkItem, kItems> items{};
        for (uint32_t i = 0; i < kItems; ++i)
        {
            items[i] = {i, 0, 1, 1};
        }
        return items;
    }();

    auto Elapsed(Clock::time_point start)
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    }

    GraphId Identity(uint64_t sequence)
    {
        // The host allocates operation, graph and submission IDs in that order.
        const auto operation = 3 * sequence;
        return {kRun, operation, operation + 1, operation + 2, sequence};
    }

    GraphId Produce(EvidenceIndex* index, uint64_t sequence)
    {
        const auto id = Identity(sequence);
        const Publication publication{1, sequence, 1};
        constexpr TimingSource source{1, 1, 1, 2};
        Submission row{{id, source}, sequence, publication, Delivery::Pending};
        row.skipped = AcquireSkip::NotReady;
        Require(!index || index->Append(row), "append");
        Require(row.DeliverTiming(id, source, 100.0) &&
                    row.DeliverWork(publication, id.point, WorkCounts{kItems, kItems}),
                "deliver");
        Require(!index || index->Update(row, kPrefix), "update");
        return id;
    }

    void CheckBudgets()
    {
        EvidenceIndex probe(kRun, kLive, kRetention);
        auto live = kLive;
        auto retention = kRetention;
        live.summaryBytes = probe.Usage().reservedSummaryBytes;
        retention.bytes = probe.Retained().reservedBytes;
        EvidenceIndex exact(kRun, live, retention);
        for (auto* limit : {&live.summaryBytes, &live.payloadBytes, &retention.bytes})
        {
            --*limit;
            bool rejected = false;
            try
            {
                EvidenceIndex insufficient(kRun, live, retention);
            }
            catch (const std::length_error&)
            {
                rejected = true;
            }
            ++*limit;
            Require(rejected, "accepted a budget one byte short");
        }
    }

    // Reuse the exact receipts from a settled independent graph. File decoding
    // and building the live entry take place before the repeated CPU queries.
    void QueryGraph(const std::filesystem::path& package, bool freeze)
    {
        const auto source = ReadPackage(package);
        const auto& record = std::get<ArchivedExecution>(source.evidence.at(0).description);
        const auto& row = record.row.submission;
        const auto id = row.primary.id;
        Require(!row.publication && !row.Pending() && row.work == Delivery::NotSelected &&
                    row.primary.timing == Delivery::Available && record.items.empty(),
                "expected a settled independent graph");
        EvidenceIndex index(id.run, {1, 4, 4096, 0, 0, 0}, {1, 1, 1, 0, 4096});
        Require(index.Append(row), "graph index");
        const auto start = Clock::now();
        for (size_t i = 0; i < kOperations; ++i)
        {
            const auto* entry = index.Find(id);
            Require(entry && entry->submission.primary.id == id, "missing independent graph");
            if (freeze)
            {
                const auto held = index.Hold(id);
                auto reader = index.Freeze(held.key);
                Require(reader && index.Release(held.key) && reader->row.submission == row &&
                            reader->items.empty(),
                        "changed graph");
            }
        }
        const auto elapsed = Elapsed(start);
        Require(!index.Retained().activeBytes, "retained graph");
        std::cout << Json{{"elapsedNs", elapsed},
                          {"targets", kOperations},
                          {"run", id.run},
                          {"operation", id.operation},
                          {"output", row.output.has_value()},
                          {"peakBytes", index.Retained().peakBytes}}
                         .dump()
                  << '\n';
    }

    void Export(const std::filesystem::path& directory)
    {
        EvidenceIndex index(kRun, kLive, kRetention);
        const auto id = Produce(&index, 1);
        const auto held = index.Hold(id, {0, kItems});
        auto reader = index.Freeze(held.key);
        Require(reader && index.Release(held.key), "freeze for export");
        const auto start = Clock::now();
        const auto encoded = detail::EncodeSnapshot(*reader);
        const auto encodeNs = Elapsed(start);
        const auto stage = Clock::now();
        const auto package = StagedPackage::StageSnapshot(*reader, directory);
        const auto stageNs = Elapsed(stage);
        reader = {};
        Require(!index.Retained().activeBytes, "export pinned the reader");
        const auto publish = Clock::now();
        package.Publish();
        const auto publishNs = Elapsed(publish);
        const auto read = Clock::now();
        const auto archive = ReadPackage(directory);
        const auto readNs = Elapsed(read);
        const auto& result = std::get<ArchivedExecution>(archive.evidence.at(0).description);
        Require(result.row.submission.primary.id == id &&
                    std::ranges::equal(result.items, kPrefix) &&
                    archive.artifacts.at(0).bytes == encoded.bytes,
                "changed export");
        // Stage includes encoding, manifest construction and all file writes.
        // The standalone encoding probe is independent and must not be added again.
        std::cout << Json{{"encodeNs", encodeNs},
                          {"stageNs", stageNs},
                          {"publishNs", publishNs},
                          {"readNs", readNs},
                          {"executionBytes", encoded.bytes.size()},
                          {"manifestBytes",
                           std::filesystem::file_size(directory / "manifest.json")}}
                         .dump()
                  << '\n';
    }

    enum class Action
    {
        Off,
        Idle,
        Index,
        Find,
        Changes,
        Page,
        Hold,
        Freeze,
        Share,
        Separate,
        Pressure,
        One,
        Two,
        Conflict,
        Locked
    };
    constexpr std::array<std::string_view, 15> kNames{
        "off",   "idle",     "index",    "find", "changes", "page",     "hold",  "freeze",
        "share", "separate", "pressure", "one",  "two",     "conflict", "locked"};

    void Observe(Action action, GraphId id)
    {
        constexpr auto granted = Decision::Granted;
        const WorkTarget target{kRun, id.operation, kItems, true};
        WorkObservation once(target);
        const WorkOffer offer{target, granted, kDetailedBytes};
        if (action == Action::Locked)
        {
            Require(once.Check({.target = target,
                                .reader = 1,
                                .byteLimit = kDetailedBytes,
                                .allowUpgrade = false},
                               offer, 0) == Decision::Locked &&
                        !once.SubmitCalls(),
                    "locked workload changed");
            return;
        }
        Require(once.Request({target, 1, kDetailedBytes}) == granted, "first request");
        if (action != Action::One)
        {
            Require(once.Request({target, 2, kDetailedBytes}) == granted, "compatible request");
        }
        if (action == Action::Conflict)
        {
            auto other = target;
            --other.capacity;
            Require(once.Request({other, 3, kDetailedBytes}) == granted, "changed target");
        }
        Require(once.Seal(offer, 0) &&
                    (action != Action::Conflict || (once.Find(3)->state == JobState::Rejected &&
                                                    once.Find(3)->work == Decision::Conflict)) &&
                    once.Submitted(id) && once.SubmitCalls() == 1 &&
                    once.Work(id, WorkCounts{kItems, kItems}, kPrefix, 1) && once.Items(1) &&
                    (action == Action::One ||
                     (once.Items(2) && once.Items(1)->data() == once.Items(2)->data())) &&
                    once.Retire({id.point}, false),
                "unexpected physical observation");
    }

    void Measure(Action action)
    {
        const auto setup = Clock::now();
        std::optional<EvidenceIndex> store;
        if (action != Action::Off)
        {
            store.emplace(kRun, kLive, kRetention);
        }
        const auto setupNs = Elapsed(setup);
        auto* index = action == Action::Off || action == Action::Idle ? nullptr : &*store;
        std::array<IndexedEvidence, kPeriod> rows{};
        std::array<IndexChange, 3 * kPeriod> changes{};
        std::array<SnapshotReader, 2> slow;
        auto cursor = index ? index->Head() : IndexCursor{};
        size_t projected = 0, accepted = 0, rejected = 0;
        // Fill the rolling ring before timing. Every measured publication evicts one row.
        for (size_t i = 1; i <= kRows; ++i)
        {
            Produce(index, i);
        }
        if (index)
        {
            cursor = index->Head();
        }
        const auto start = Clock::now();
        for (size_t i = 1; i <= kOperations; ++i)
        {
            const auto id = Produce(index, kRows + i);
            if (i % kPeriod || action <= Action::Index)
            {
                continue;
            }
            if (action == Action::Changes)
            {
                const auto page = index->Changes(cursor, changes);
                Require(page.status == PageStatus::Ready && !page.more &&
                            page.written == changes.size() &&
                            changes.back().operation == id.operation,
                        "missing changes");
                cursor = page.next;
                projected += page.written * sizeof(IndexChange);
            }
            else if (action == Action::Page)
            {
                const auto page = index->Browse(
                    {index->Head({Identity(kRows + i - kPeriod + 1).operation, id.operation})},
                    rows);
                Require(page.status == PageStatus::Ready && page.written == kPeriod && !page.more &&
                            rows.back().submission.primary.id == id,
                        "wrong page");
                projected += page.written * sizeof(IndexedEvidence);
            }
            else if (action == Action::Find)
            {
                const auto* item = index->Find(id);
                Require(item && item->submission.primary.id == id && item->submission.counts &&
                            item->submission.counts->effective == kItems,
                        "wrong lookup");
            }
            else if (action >= Action::One)
            {
                Observe(action, id);
            }
            else
            {
                // Leave both readers in place across two full turns of the ring.
                constexpr size_t kCycle = 2 * kRows / kPeriod;
                const auto phase = (i / kPeriod - 1) % kCycle;
                const auto held = index->Hold(id, {0, kItems});
                Require(bool(held), "hold");
                if (action != Action::Hold)
                {
                    auto reader = index->Freeze(held.key);
                    if (action == Action::Pressure && phase >= slow.size())
                    {
                        Require(reader.Failure() == RetentionFailure::Busy, "reader limit");
                        ++rejected;
                    }
                    else
                    {
                        Require(reader && reader->row.submission.primary.id == id &&
                                    reader->items.size() == kItems,
                                "wrong frozen result");
                        ++accepted;
                        if (action == Action::Share || action == Action::Separate)
                        {
                            const auto before = index->Retained();
                            auto second =
                                action == Action::Share ? reader.Share() : index->Freeze(held.key);
                            const auto during = index->Retained();
                            Require(second && during.readers == 2 &&
                                        during.versions == (action == Action::Share ? 1u : 2u) &&
                                        (before.activeBytes == during.activeBytes) ==
                                            (action == Action::Share) &&
                                        second->items.data() == reader->items.data(),
                                    "incorrect sharing");
                        }
                        if (action == Action::Pressure)
                        {
                            slow[phase] = std::move(reader);
                        }
                    }
                }
                Require(index->Release(held.key), "release");
                if (action == Action::Pressure && phase == kCycle - 1)
                {
                    Require(!index->Find(slow[0]->row.submission.primary.id) &&
                                std::ranges::equal(slow[0]->items, kPrefix),
                            "eviction lost a reader");
                    slow = {};
                    Require(!index->Retained().activeBytes, "leaked after pressure");
                }
            }
        }
        const auto elapsed = Elapsed(start);
        const auto live = store ? store->Usage() : IndexUsage{};
        const auto retained = store ? store->Retained() : RetentionUsage{};
        Require(!retained.activeBytes && retained.rejected == rejected && !live.rejected &&
                    live.evicted == (index ? kOperations : 0),
                "unsettled trace");
        std::cout << Json{{"setupNs", setupNs},
                          {"elapsedNs", elapsed},
                          {"publications", kOperations},
                          {"targets", action > Action::Index ? kOperations / kPeriod : 0},
                          {"projectedBytes", projected},
                          {"summaryBytes", live.reservedSummaryBytes},
                          {"payloadBytes", live.reservedPayloadBytes},
                          {"evicted", live.evicted},
                          {"retentionBytes", retained.reservedBytes},
                          {"peakBytes", retained.peakBytes},
                          {"activeBytes", retained.activeBytes},
                          {"frozen", accepted},
                          {"busy", rejected}}
                         .dump()
                  << '\n';
    }
}

int main(int argc, char** argv)
try
{
    Require(argc == 2 || argc == 3, "expected action or export directory");
    const std::string_view name = argv[1];
    if (name == "export" && argc == 3)
    {
        Export(argv[2]);
    }
    else if ((name == "graph-find" || name == "graph-freeze") && argc == 3)
    {
        QueryGraph(argv[2], name == "graph-freeze");
    }
    else if (name == "check" && argc == 2)
    {
        CheckBudgets();
        Measure(Action::Pressure);
    }
    else
    {
        const auto it = std::ranges::find(kNames, name);
        Require(argc == 2 && it != kNames.end(), "unknown cost trace");
        Measure(static_cast<Action>(it - kNames.begin()));
    }
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
