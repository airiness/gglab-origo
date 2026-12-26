#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <ratio>

namespace origo::platform
{
    struct EventWait
    {
        uint32_t timeoutMs;
        int64_t relativeDueTime; // Negative 100 ns ticks for SetWaitableTimer, or zero to skip it.
    };

    inline EventWait PlanEventWait(std::optional<std::chrono::nanoseconds> timeout) noexcept
    {
        using namespace std::chrono;
        constexpr auto kInfinite = std::numeric_limits<uint32_t>::max();
        if (!timeout)
        {
            return {kInfinite, 0};
        }
        constexpr nanoseconds kMaxWait = milliseconds{kInfinite - 1};
        const auto remaining = std::clamp(*timeout, nanoseconds::zero(), kMaxWait);
        using TimerTick = duration<int64_t, std::ratio<100, std::nano::den>>;
        // Round independently so the message timeout cannot quantize the high-resolution timer.
        return {static_cast<uint32_t>(ceil<milliseconds>(remaining).count()),
                -ceil<TimerTick>(remaining).count()};
    }
}
