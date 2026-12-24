#pragma once

#include <origo/capture/Retention.h>

#include <cstddef>
#include <memory>
#include <span>

namespace origo::capture
{
    struct IndexBudget
    {
        size_t records, changes, summaryBytes;
        size_t payloadSlots, itemsPerSlot, payloadBytes;
        // Charge one fixed projection per live row, hold and version to their budgets.
        size_t sceneBytes = 0;
    };

    struct IndexUsage
    {
        size_t reservedSummaryBytes = 0, reservedPayloadBytes = 0;
        size_t reservedSceneBytes = 0;
        size_t records = 0, peakRecords = 0, payloadBytes = 0, peakPayloadBytes = 0;
        uint64_t evicted = 0, rejected = 0, payloadEvicted = 0, payloadRejected = 0;
        uint64_t evictedThrough = 0, profileGaps = 0;
    };

    enum class ChangeKind
    {
        Published,
        Updated,
        Evicted,
        ProfileGap,
        HeldUpdate
    };

    // A notification invalidates the previous live view. Resolve the current row by
    // identity, or browse again after a gap. Eviction leaves no payload reference.
    struct IndexChange
    {
        uint64_t position, operation;
        ChangeKind kind;
    };

    struct OperationRange
    {
        uint64_t first = 1, last = UINT64_MAX;
        bool operator==(const OperationRange&) const = default;
    };

    struct IndexCursor
    {
        uint64_t run, position;
        OperationRange range;
        bool operator==(const IndexCursor&) const = default;
    };

    enum class PageStatus
    {
        Ready,
        Stale,
        Gap
    };

    struct Page
    {
        PageStatus status = PageStatus::Ready;
        size_t written = 0;
        bool more = false;
    };

    struct BrowseCursor
    {
        IndexCursor cutoff;
        uint64_t afterOperation = 0;
    };

    struct BrowsePage : Page
    {
        BrowseCursor next;
        // Earlier operations have unknown coverage, including holes in a sparse run.
        uint64_t evictedThrough;
    };

    struct ChangePage : Page
    {
        IndexCursor next, cutoff;
        uint64_t earliest;
    };

    // One writer per Run. Construct before observing. All subsequent operations are
    // bounded, non-allocating and synchronous. Find borrows until the next mutation.
    class EvidenceIndex
    {
    public:
        EvidenceIndex(uint64_t run, IndexBudget budget, RetentionBudget retention = {});
        [[nodiscard]] HoldResult Hold(GraphId primary, WorkRange selection = {}) noexcept;
        [[nodiscard]] bool Release(HoldKey key) noexcept;
        [[nodiscard]] SnapshotReader Freeze(HoldKey key) const noexcept;
        [[nodiscard]] RetentionUsage Retained() const noexcept;
        // Delivery adapters also match a retained operation outside the live ring.
        [[nodiscard]] const Submission* Tracked(GraphId primary) const noexcept;
        void ProfileThrough(uint64_t generation, uint64_t position) noexcept;
        EvidenceIndex(const EvidenceIndex&) = delete;
        EvidenceIndex& operator=(const EvidenceIndex&) = delete;
        [[nodiscard]] const IndexUsage& Usage() const noexcept { return m_Usage; }
        [[nodiscard]] IndexCursor Head(OperationRange range = {}) const noexcept
        {
            return {m_Run, m_Position, range};
        }

        // Publish in execution order. Later updates may arrive in any order.
        [[nodiscard]] bool Append(const Submission& row,
                                  const SceneEvidence* scene = nullptr) noexcept;
        [[nodiscard]] bool Update(const Submission& row,
                                  std::optional<std::span<const WorkItem>> prefix = {},
                                  const SceneResults* results = nullptr) noexcept;
        [[nodiscard]] const SceneEvidence* Scene(GraphId primary) const noexcept;
        [[nodiscard]] bool SetProfile(GraphId primary,
                                      std::optional<ProfileSummary> summary) noexcept;
        void ProfileGap() noexcept;

        [[nodiscard]] const IndexedEvidence* Find(GraphId primary) const noexcept;
        [[nodiscard]] BrowsePage Browse(BrowseCursor cursor,
                                        std::span<IndexedEvidence> rows) const noexcept;
        [[nodiscard]] ChangePage Changes(IndexCursor after, std::span<IndexChange> changes,
                                         std::optional<IndexCursor> cutoff = {}) const noexcept;
        // An available empty list returns zero. A missing list or invalid offset returns nullopt.
        [[nodiscard]] std::optional<size_t> ReadWork(GraphId primary, size_t first,
                                                     std::span<WorkItem> items) const noexcept;

    private:
        struct Entry
        {
            IndexedEvidence evidence;
            size_t slot = SIZE_MAX;
        };
        [[nodiscard]] const Entry& At(size_t ordinal) const noexcept;
        [[nodiscard]] Entry* Locate(GraphId id) noexcept;
        [[nodiscard]] const Entry* Locate(GraphId id) const noexcept;
        bool Reject() noexcept;
        void Notify(uint64_t operation, ChangeKind kind) noexcept;
        void ReleasePayload(Entry& entry) noexcept;
        void Store(Entry& entry, std::span<const WorkItem> items) noexcept;
        uint64_t m_Run, m_Position = 0;
        size_t m_First = 0, m_RecordCapacity, m_ChangeCapacity, m_PayloadSlots, m_ItemsPerSlot;
        IndexUsage m_Usage;
        std::unique_ptr<Entry[]> m_Entries;
        std::unique_ptr<SceneEvidence[]> m_Scenes;
        std::unique_ptr<IndexChange[]> m_Changes;
        std::unique_ptr<Entry*[]> m_Owners;
        std::unique_ptr<WorkItem[]> m_Work;
        detail::RetentionOwner m_Retention;
    };
}
