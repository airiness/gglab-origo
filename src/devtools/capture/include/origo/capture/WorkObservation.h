#pragma once

#include <origo/capture/ExecutionSnapshot.h>

#include <array>
#include <cstddef>

namespace origo::capture
{
    // One frozen attempt, with one possible Statistics -> Detailed upgrade.
    // Capacity and culling are inherited from the business view, never negotiated.
    struct WorkTarget
    {
        uint64_t run, operation;
        uint32_t capacity;
        bool frustumCulling;
        bool operator==(const WorkTarget&) const = default;
    };

    enum class Decision
    {
        Granted,
        WrongTarget,
        Conflict,
        Locked,
        NotLoaded,
        Unsupported,
        OverLimit,
        Busy,
        AllocationFailed,
        Expired,
        Cancelled,
        Failed,
        Unknown
    };

    struct WorkOffer
    {
        WorkTarget target;
        Decision availability;
        uint64_t bytes;
    };

    enum class Companion
    {
        None,
        Optional,
        Required
    };

    struct WorkDemand
    {
        WorkTarget target;
        uint64_t reader;
        uint64_t byteLimit;
        // Absolute host clock ticks. Zero means no deadline.
        uint64_t deadline = 0;
        Companion companion = Companion::None;
        bool allowPartial = false;
        bool publish = false;
        bool allowUpgrade = true;
    };

    enum class JobState
    {
        Requested,
        Waiting,
        Ready,
        Complete,
        Partial,
        Rejected,
        Cancelled,
        Expired,
        Failed
    };

    struct WorkJob
    {
        WorkDemand demand;
        JobState state = JobState::Requested;
        Decision work = Decision::Granted;
        std::optional<Decision> companion{};
    };

    enum class BatchState
    {
        Open,
        Recording,
        Cancelling,
        Submitted,
        Released,
        Isolated
    };

    // Values belong to the three fixed queues in this Run. The host verifies
    // native ownership and projects zero for an unused queue.
    struct LastUse
    {
        uint64_t graphics = 0, compute = 0, copy = 0;
    };

    // Host-thread only. One shared physical Work and at most one additional
    // producer item (same version, position and range for every interested job).
    // All storage is owned before recording. No backend calls or implicit retries.
    class WorkObservation
    {
    public:
        explicit WorkObservation(WorkTarget target) noexcept : m_Target(target) {}
        WorkObservation(const WorkObservation&) = delete;
        WorkObservation& operator=(const WorkObservation&) = delete;

        [[nodiscard]] Decision Check(const WorkDemand& request, WorkOffer offer,
                                     uint64_t now) const noexcept;
        [[nodiscard]] Decision Request(WorkDemand request) noexcept;
        [[nodiscard]] bool Cancel(uint64_t reader) noexcept;
        void Expire(uint64_t now) noexcept;

        // Recheck the current offer at the final pre-record boundary. Return
        // false to keep the original business request. The producer keeps or
        // returns its provisional companion reservation according to NeedsCompanion.
        [[nodiscard]] bool Seal(WorkOffer offer, uint64_t now,
                                Decision companion = Decision::Unsupported) noexcept;
        [[nodiscard]] bool NeedsCompanion() const noexcept;
        // Select the fallback before recording. Apply a late refusal to the same
        // provisional readers before binding the surviving work to a submission.
        [[nodiscard]] bool RequiresCompanionForWork() const noexcept;
        // The extra Work could not be built. No companion was recorded either.
        [[nodiscard]] bool RejectWork(Decision reason) noexcept;
        [[nodiscard]] bool RejectCompanion(Decision reason) noexcept;
        [[nodiscard]] bool Refused(uint64_t graph) noexcept;
        [[nodiscard]] bool Submitted(GraphId graph, LastUse last = {}) noexcept;
        void Abort(bool pending) noexcept;
        void Cancelled() noexcept;
        void Isolate() noexcept;

        // A producer may retry reception while it owns the result. Only the
        // final transfer (including a failed result) consumes the ticket.
        [[nodiscard]] bool Work(GraphId graph, std::optional<WorkCounts> counts,
                                std::span<const WorkItem> prefix, uint64_t now) noexcept;
        [[nodiscard]] bool Other(GraphId graph, bool success, uint64_t now) noexcept;
        [[nodiscard]] bool Publish(uint64_t reader, bool success) noexcept;
        [[nodiscard]] bool Retire(LastUse completed, bool borrowed) noexcept;

        [[nodiscard]] BatchState State() const noexcept { return m_State; }
        [[nodiscard]] const WorkJob* Find(uint64_t reader) const noexcept;
        [[nodiscard]] const std::optional<GraphId>& Bound() const noexcept { return m_Bound; }
        [[nodiscard]] size_t SubmitCalls() const noexcept { return m_Submits; }
        [[nodiscard]] std::optional<std::span<const WorkItem>>
        Items(uint64_t reader) const noexcept;
        [[nodiscard]] const std::optional<WorkCounts>& Counts() const noexcept { return m_Counts; }
        [[nodiscard]] WorkTarget Target() const noexcept { return m_Target; }
        [[nodiscard]] uint64_t Bytes() const noexcept { return m_Bytes; }

    private:
        void Settle() noexcept;
        void MarkUndelivered(WorkJob& job, Decision reason) const noexcept;
        void Fail(Decision reason) noexcept;
        WorkTarget m_Target;
        std::array<WorkJob, 8> m_Jobs{};
        std::array<WorkItem, 64> m_Prefix{};
        std::optional<GraphId> m_Bound;
        std::optional<WorkCounts> m_Counts;
        LastUse m_Last{};
        BatchState m_State = BatchState::Open;
        uint64_t m_RetryGraph = 0;
        size_t m_Submits = 0;
        uint64_t m_Bytes = 0;
        bool m_WorkPending = false, m_OtherPending = false;
    };
}
