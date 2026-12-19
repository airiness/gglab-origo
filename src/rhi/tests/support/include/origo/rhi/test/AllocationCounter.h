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

        // Inject a single failed allocation of the specified size while this counter is active.
        void FailNextAllocationOfSize(size_t bytes) { m_FailSize = bytes; }
        // A one-shot diagnostic allocation failure, independent of the measured device.
        static void FailNextAllocation() noexcept { FailNextAllocation(0); }
        static void FailNextAllocation(size_t minimumBytes) noexcept;
        static bool ClearPendingFailure() noexcept;
        static void Record(size_t bytes);

    private:
        const TestDevice& m_Device;
        uint64_t m_SubmissionValue;
        size_t m_PresentAttempts;
        AllocationCounts& m_Counts;
        size_t m_FailSize = 0;
    };
}
