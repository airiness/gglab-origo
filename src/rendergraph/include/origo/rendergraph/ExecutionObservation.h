#pragma once

#include <origo/profiling/Context.h>

namespace origo::rendergraph
{
    // One serialized source per host run. Zero always means unobserved or exhausted.
    class ExecutionIds
    {
    public:
        explicit ExecutionIds(uint64_t run) noexcept : m_Run(run) {}
        ExecutionIds(const ExecutionIds&) = delete;
        ExecutionIds& operator=(const ExecutionIds&) = delete;

        [[nodiscard]] uint64_t Run() const noexcept { return m_Run; }
        [[nodiscard]] uint64_t Next() noexcept
        {
            return m_Run && m_Last != UINT64_MAX ? ++m_Last : 0;
        }

    private:
        uint64_t m_Run;
        uint64_t m_Last = 0;
    };

    struct ExecutionKey
    {
        uint64_t run = 0;
        uint64_t operation = 0;
        uint64_t graph = 0;
        uint64_t submission = 0;
        bool operator==(const ExecutionKey&) const = default;
    };

    enum class ExecutionStatus
    {
        None,
        Recorded,
        NotEnqueued,
        Submitted,
        Cancelled,
        Failed
    };

    struct ExecutionResult
    {
        ExecutionKey key;
        ExecutionStatus status = ExecutionStatus::None;
        // Only populated for an owned business submission. A cancellation has no business point.
        uint64_t point = 0;
    };

    struct CommandCounts
    {
        uint64_t passes = 0;
        uint64_t barriers = 0;
        // Main synchronization plan, before and after applying previous transient
        // accesses. Capture copies add their own barriers outside this list.
        uint64_t baseBarriers = 0;
        uint64_t resolvedBarriers = 0;
        uint64_t draws = 0;
        uint64_t dispatches = 0;
        profiling::Count dispatchGroups;
        profiling::Count bufferCopyBytes;
    };

    // Borrowed for one synchronous call. Supply the same host source on each retry.
    // The batch retains only numeric identity. The host distributes result by value.
    struct ExecutionObservation
    {
        ExecutionIds& ids;
        uint64_t operation;
        ExecutionResult result{};
        // Ignored (including reset) when command instrumentation was compiled out.
        CommandCounts* commands = nullptr;
        profiling::Context cpu{};
        profiling::ScopeId recordScope{};
        profiling::ScopeId submitScope{};

        void Reset() noexcept;
    };
}
