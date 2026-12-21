#pragma once

#include <origo/core/Require.h>

#include <atomic>
#include <cstdint>
#include <random>

namespace origo::app
{
    // Reports from separate processes can be opened together. Start each process
    // in a fresh range and share the sequence across both hosts on Hub re-entry.
    [[nodiscard]] inline uint64_t NewExecutionRun()
    {
        static std::atomic<uint64_t> next{
            []
            {
                std::random_device source;
                return std::uniform_int_distribution<uint64_t>{1, UINT64_MAX / 2}(source);
            }()};
        const auto run = next.fetch_add(1);
        core::Require(run != 0, "Execution run IDs exhausted");
        return run;
    }
}
