#pragma once

#include <cstddef>
#include <cstdint>

namespace origo::rhi::test
{
    class TestDevice;

    struct AllocationCounts
    {
        size_t beforeEnqueue = 0;
        size_t afterEnqueue = 0;
        size_t afterPresentEntry = 0;
    };

    class AllocationCounter
    {
    public:
        AllocationCounter(const TestDevice& device, uint64_t submissionValue,
                          AllocationCounts& counts) noexcept;
        ~AllocationCounter();
        AllocationCounter(const AllocationCounter&) = delete;
        AllocationCounter& operator=(const AllocationCounter&) = delete;

        // Fail the next matching allocations while this counter is active.
        void FailNextAllocationOfSize(size_t bytes, size_t attempts = 1)
        {
            m_FailSize = bytes;
            m_Remaining = attempts;
        }
        [[nodiscard]] size_t RemainingFailures() const { return m_Remaining; }
        // A one-shot diagnostic allocation failure, independent of the measured device.
        static void FailNextAllocation() noexcept { FailNextAllocation(0); }
        static void FailNextAllocation(size_t minimumBytes) noexcept;
        // Keep failing through every fallback until the test clears this thread.
        static void FailUntilCleared() noexcept;
        static bool ClearPendingFailure() noexcept;
        static void Record(size_t bytes);

    private:
        const TestDevice& m_Device;
        uint64_t m_SubmissionValue;
        size_t m_PresentAttempts;
        AllocationCounts& m_Counts;
        size_t m_FailSize = 0;
        size_t m_Remaining = 0;
    };
}
