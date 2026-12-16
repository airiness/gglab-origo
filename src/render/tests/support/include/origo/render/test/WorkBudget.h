#pragma once

#include <cstdint>

namespace origo::render::test
{
    // Independent wire sizes. Do not derive the test budget from the render planner.
    constexpr uint64_t kItemBytes = 16;
    constexpr uint64_t kCheckBytes = 96;
    constexpr uint64_t kLoadBytes = 16;
    constexpr uint64_t kReservationBytes = 16;
    constexpr uint64_t kMetadataBytes = 16;
    constexpr uint64_t kStatisticsBytes = 3 * kMetadataBytes;

    constexpr uint32_t DetailedDispatches(uint32_t capacity)
    {
        // Fixed clear/build, compact clear/append/finalize, optional check clear/consume.
        return 2 + 3 + (capacity ? 2 : 0);
    }

    constexpr uint32_t DetailedCopies(uint32_t capacity)
    {
        // Fixed array, three metadata buffers, optional list and checks.
        return 1 + 3 + (capacity ? 2 : 0);
    }

    struct WorkBudget
    {
        uint32_t maps;
        uint32_t capacity;
        uint32_t recordedInstances = 0;
        bool listGuard = false;

        constexpr uint64_t ComparisonBytes() const
        {
            return kStatisticsBytes + kItemBytes * maps + kItemBytes * capacity +
                   kReservationBytes * recordedInstances + (listGuard ? kItemBytes : 0);
        }

        constexpr uint64_t ConsumptionBytes() const
        {
            return ComparisonBytes() + kCheckBytes * capacity;
        }

        constexpr uint64_t TracedBytes() const
        {
            // A zero-capacity dispatch has neither check storage nor a check guard.
            return ConsumptionBytes() + (capacity ? kCheckBytes + kLoadBytes * capacity : 0);
        }
    };
}
