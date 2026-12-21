#pragma once

#include <origo/profiling/Session.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace origo::profiling
{
    // Fixed payloads include the worst case for every retained member. A producer must
    // reject an oversized selection rather than silently truncating the last interval.
    inline constexpr size_t kMaxTimedPasses = 32;
    inline constexpr size_t kMaxScopes = 24;
    inline constexpr size_t kMaxCounters = 64;
    // Include the terminator. A selection must fit the same field as a delivered pass.
    using PassName = std::array<char, 96>;

    enum class Availability
    {
        NotSelected,
        NotBuilt,
        Unsupported,
        Rejected,
        BudgetFull,
        Pending,
        Available,
        ReadFailed,
        InvalidIdentity,
        FailedValidation,
        TimedOut,
        Cancelled
    };
    enum class Presentation
    {
        NoOutput,
        Offscreen,
        Pending,
        Presented,
        Suboptimal,
        OutOfDate,
        Failed
    };
    enum class Attempt
    {
        Started,
        Recorded,
        Rejected,
        Cancelled,
        Submitted,
        Unknown
    };
    enum class AcquireSkip
    {
        None,
        NotReady,
        Timeout,
        OutOfDate
    };
    enum class TimingDetail
    {
        Off,
        Graph,
        Selected,
        All
    };
    enum class TimestampStage
    {
        Unknown,
        AllCommands,
        EndOfPipe
    };
    enum class GpuFailure
    {
        None,
        ReadBackend,
        ReadInvalidUsage,
        ReadDeviceLost,
        ReadExecutionUnknown,
        ReadOutOfDescriptors,
        DecodeInvalidClock,
        DecodeMismatchedRecording,
        DecodeInvalidRange,
        DecodeAmbiguousWrap,
        DecodeNameTooLong
    };

    [[nodiscard]] const char* GpuFailureName(GpuFailure failure) noexcept;

    struct Submission
    {
        uint64_t graph = 0;
        uint64_t submission = 0;
        uint64_t point = 0;
        uint64_t device = 0;
        uint32_t queue = 0;
        bool operator==(const Submission&) const = default;
    };

    struct Interval
    {
        uint64_t begin = 0;
        uint64_t end = 0;
        double nanoseconds = 0;
    };

    struct PassTime
    {
        PassName name{};
        size_t index = 0;
        size_t occurrence = 0;
        uint32_t kind = 0;
        Interval body{};
        size_t occurrenceCount = 0;
    };

    struct GpuRecord
    {
        struct BarrierTotals
        {
            uint64_t base = 0, resolved = 0, recorded = 0;
            bool operator==(const BarrierTotals&) const = default;
        };
        Submission id;
        Availability state = Availability::NotSelected;
        uint64_t collected = 0;
        uint64_t collectedNs = 0;
        uint64_t page = 0;
        uint64_t generation = 0;
        uint64_t domain = 0;
        uint64_t upperBoundNs = 0;
        uint64_t ticksPerSecond = 0;
        double nanosecondsPerTick = 0;
        uint32_t validBits = 0;
        TimestampStage stage = TimestampStage::Unknown;
        uint32_t issue = 0; // Admission decision, preserved even when a fallback later fails.
        GpuFailure failure = GpuFailure::None;
        Interval graph;
        size_t count = 0;
        std::array<PassTime, kMaxTimedPasses> passes{};
        TimingDetail requested = TimingDetail::Off;
        TimingDetail actual = TimingDetail::Off;
        PassName target{};
        Attempt attempt = Attempt::Started;
        std::optional<size_t> targetOccurrence;
        std::optional<BarrierTotals> barriers;
    };

    struct WorkRecord
    {
        Availability state = Availability::NotSelected;
        uint64_t collected = 0;
        uint32_t tested = 0;
        uint32_t passed = 0;
        uint32_t requested = 0;
        uint32_t effective = 0;
        uint32_t dropped = 0;
        uint32_t invalid = 0;
        bool evidence = false;
        uint32_t invalidInputs = 0;
        uint32_t numericFallbacks = 0;
        uint32_t overflow = 0;
        uint64_t collectedNs = 0;
    };

    struct HostSpan
    {
        uint64_t calls = 0;
        uint64_t nanoseconds = 0;
    };

    // Work since the previous operation started, including ticks that could not start one.
    // A frame slot check is a nonblocking query. Only explicit waits belong in eventWait.
    struct HostTiming
    {
        uint64_t startNs = 0;
        std::optional<uint64_t> intervalNs;
        HostSpan poll;
        HostSpan presentRetry;
        HostSpan frameCheck;
        uint64_t frameNotReady = 0;
        HostSpan eventWait;
        HostSpan profileDelivery; // Subset of poll, including timing decode and history delivery.
    };

    struct Sample
    {
        // One primary graph (scene or independent) and its optional output.
        static constexpr size_t kGraphs = 2;
        static constexpr size_t kWorkloadBytes = 48;
        static constexpr size_t kUploadTables = 4;
        static constexpr size_t kMaxGraphRecords = 1 + kMaxTimedPasses;
        // The operation and Work each contribute one record in addition to CPU and GPU data.
        static constexpr size_t kMaxRecords =
            1 + kMaxScopes + kMaxCounters + kGraphs * kMaxGraphRecords + 1;

        OperationKey key{};
        uint64_t configuration = 1;
        uint64_t step = 0;
        Attempt attempt = Attempt::Started;
        bool valid = true;
        // Keep the host's workload identity even when the current menu or scene changes.
        std::array<char, kWorkloadBytes> workload{};
        std::optional<HostTiming> host;
        uint64_t reuseWaitPoint = 0;

        // Publication, workload and view at submission.
        uint64_t scene = 0;
        uint64_t sequence = 0;
        uint64_t revision = 0;
        uint64_t uploadBytes = 0;
        std::array<uint64_t, kUploadTables> uploads{};
        uint64_t draws = 0;
        uint64_t triangles = 0;
        std::array<float, 16> worldToView{};
        uint32_t width = 0, height = 0;
        float verticalFovRadians = 0, nearPlaneMeters = 0;

        // Color production and the downstream output that actually consumed it.
        uint64_t color = 0;
        uint64_t producerPoint = 0;
        uint64_t producerColor = 0;
        AcquireSkip acquireSkip = AcquireSkip::None;
        Presentation presentation = Presentation::NoOutput;
        GpuRecord sceneGraph;
        GpuRecord outputGraph;

        // Preserve the request independently of the replaceable delivery payload.
        bool detailed = false, frustumCulling = false;
        std::optional<uint32_t> workCapacity;
        WorkRecord work;

        Sampling sampling{};
        uint64_t ticksPerSecond = 0;
        Diagnostics diagnostics{};
        size_t scopeCount = 0;
        size_t counterCount = 0;
        std::array<ScopeRecord, kMaxScopes> scopes{};
        std::array<CounterRecord, kMaxCounters> counters{};

        [[nodiscard]] std::string_view Workload() const noexcept
        {
            return {workload.data(),
                    static_cast<size_t>(std::find(workload.begin(), workload.end(), '\0') -
                                        workload.begin())};
        }

        [[nodiscard]] bool Eligible() const noexcept;
        [[nodiscard]] bool Pending() const noexcept;
        [[nodiscard]] bool CopyCpu(const OperationBlock& block) noexcept;
        [[nodiscard]] size_t Records() const noexcept;
    };

    struct Handle
    {
        OperationKey key{};
        size_t slot = 0;
        bool operator==(const Handle&) const = default;
    };

    enum class ChangeKind
    {
        Published,
        Scene,
        Output,
        Work,
        Present,
        Evicted,
        Missing
    };
    struct Change
    {
        uint64_t position;
        Handle handle;
        ChangeKind kind;
        Submission origin{};
        Availability state = Availability::NotSelected;
        Presentation presentation = Presentation::NoOutput;
        double graphNs = 0;
        WorkRecord work{};
    };
    struct Cursor
    {
        uint64_t run = 0;
        uint64_t generation = 0;
        uint64_t position = 0;
        bool operator==(const Cursor&) const = default;
    };

    struct Changes
    {
        Cursor cutoff;
        Cursor next;
        uint64_t earliest;
        size_t written = 0;
        bool stale = false;
        bool gap = false;
    };

    struct Snapshot
    {
        Cursor cutoff;
        // Definition metadata uses the same static strings as the registered definitions.
        std::vector<Entry> dictionary;
        std::vector<Sample> members;
    };

    enum class Refusal
    {
        None,
        Invalid,
        TooLarge,
        Busy,
        AllocationFailed
    };
    struct Frozen
    {
        std::shared_ptr<const Snapshot> data;
        Refusal refusal = Refusal::None;
        size_t required = 0;
        size_t available = 0;
    };

    struct HistoryBudget
    {
        size_t history;
        size_t pending;
        size_t pins;
        size_t changes;
        size_t storageBytes;
        size_t snapshotBytes;
        size_t historyRecords;
    };

    // One host writer. Live references expire on the next mutation. Only a Frozen result
    // can cross a reader boundary. Pending deliveries outlive eviction independently of pins.
    class History
    {
    public:
        History(uint64_t run, uint64_t generation, HistoryBudget budget,
                std::span<const Entry> dictionary = {});
        History(const History&) = delete;
        History& operator=(const History&) = delete;
        [[nodiscard]] Cursor Head() const noexcept { return {m_Run, m_Generation, m_Position}; }
        [[nodiscard]] size_t Size() const noexcept { return m_Size; }
        [[nodiscard]] size_t SlotCount() const noexcept { return m_Slots.size(); }
        [[nodiscard]] std::span<const Entry> Definitions() const noexcept { return m_Dictionary; }
        [[nodiscard]] size_t Pending() const noexcept { return m_Pending; }
        [[nodiscard]] size_t PinsAvailable() const noexcept { return m_Budget.pins - m_Pins; }
        [[nodiscard]] size_t Rejected() const noexcept { return m_Rejected; }
        [[nodiscard]] uint64_t Evicted() const noexcept { return m_Evicted; }
        [[nodiscard]] uint64_t Missing() const noexcept { return m_Missing; }
        [[nodiscard]] Handle At(size_t index) const;
        [[nodiscard]] const Sample* Find(Handle handle) const noexcept;
        [[nodiscard]] std::optional<Handle> Append(const Sample& sample) noexcept;
        bool DeliverGpu(Handle handle, bool output, const GpuRecord& record) noexcept;
        bool DeliverWork(Handle handle, Submission origin, const WorkRecord& work) noexcept;
        bool Present(Handle handle, Submission output, Presentation status) noexcept;
        bool Hold(Handle handle) noexcept;
        // Transfer one owned pin even when a measurement has reserved all remaining pins.
        bool ReplaceHold(Handle held, Handle next) noexcept;
        void Release(Handle handle) noexcept;
        [[nodiscard]] Changes Read(Cursor after, std::span<Change> destination) const noexcept;
        [[nodiscard]] Frozen Freeze(std::span<const Handle> selection) const;
        [[nodiscard]] size_t SnapshotBytesAvailable() const noexcept
        {
            return m_Budget.snapshotBytes - m_Retained->load();
        }
        [[nodiscard]] std::optional<size_t> SnapshotBytes(size_t members) const noexcept
        {
            const size_t fixed = sizeof(Snapshot) + m_Dictionary.size() * sizeof(Entry);
            if (members > (SIZE_MAX - fixed) / sizeof(Sample))
            {
                return {};
            }
            return fixed + members * sizeof(Sample);
        }
        [[nodiscard]] bool CanFreeze(size_t members) const noexcept
        {
            const auto bytes = SnapshotBytes(members);
            return bytes && *bytes <= SnapshotBytesAvailable();
        }
        [[nodiscard]] Frozen Rebuild() const;

    private:
        friend class MeasurementWindow;
        [[nodiscard]] std::shared_ptr<Snapshot> ReserveSnapshot(size_t count, Frozen& result) const;
        struct Slot
        {
            Sample sample;
            size_t pins = 0;
            bool visible = false;
        };
        void Notify(Handle handle, ChangeKind kind) noexcept;
        void Retire(Handle handle) noexcept;
        void Settle(Handle handle, ChangeKind kind) noexcept;
        bool Reject() noexcept;
        uint64_t m_Run, m_Generation;
        HistoryBudget m_Budget;
        std::vector<Entry> m_Dictionary;
        std::vector<Slot> m_Slots;
        std::vector<size_t> m_Free;
        std::vector<Handle> m_Ring;
        std::vector<Change> m_Changes;
        std::shared_ptr<std::atomic<size_t>> m_Retained;
        uint64_t m_Position = 0, m_LastOperation = 0;
        uint64_t m_Evicted = 0, m_Missing = 0;
        size_t m_First = 0, m_Size = 0, m_Records = 0, m_Pending = 0, m_Pins = 0, m_Rejected = 0;
    };
}
