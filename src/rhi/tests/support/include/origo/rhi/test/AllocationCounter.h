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

        static void Record() noexcept;

    private:
        const TestDevice& m_Device;
        uint64_t m_SubmissionValue;
        size_t m_PresentAttempts;
        AllocationCounts& m_Counts;
    };
}
