#pragma once

#include <cstdint>

namespace origo::profiling::test
{
    // Count replaceable C++ allocations on this thread only, including over-aligned ones.
    void FailAllocation() noexcept;
    void StartProbe() noexcept;
    uint64_t StopProbe() noexcept;
}
