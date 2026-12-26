#include "../win32/EventWait.h"

#include <origo/core/Require.h>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>

namespace
{
    void Check(std::optional<std::chrono::nanoseconds> timeout, uint32_t timeoutMs, int64_t dueTime)
    {
        const auto wait = origo::platform::PlanEventWait(timeout);
        origo::core::Require(wait.timeoutMs == timeoutMs, "Incorrect message timeout");
        origo::core::Require(wait.relativeDueTime == dueTime, "Incorrect relative timer deadline");
    }
}

int main()
try
{
    using namespace std::chrono_literals;
    constexpr auto kInfinite = std::numeric_limits<uint32_t>::max();
    Check(std::nullopt, kInfinite, 0);
    Check(-1ns, 0, 0);
    Check(0ns, 0, 0);
    Check(1ns, 1, -1);
    Check(100ns, 1, -1);
    Check(101ns, 1, -2);
    Check(1ms, 1, -10'000);
    Check(1ms + 1ns, 2, -10'001);
    // At 60 Hz, a frame that did 3 ms of work has just under 14 ms left.
    Check(13'666'667ns, 14, -136'667);
    constexpr int64_t kTicksPerMs = 10'000;
    Check(std::chrono::nanoseconds::max(), kInfinite - 1, -kTicksPerMs * (kInfinite - 1));
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
