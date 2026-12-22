#include <origo/app/FramePacer.h>
#include <origo/core/Require.h>

#include <iostream>
#include <limits>
#include <ratio>
#include <stdexcept>

namespace
{
    using namespace origo::app;
    using namespace std::chrono_literals;
    using origo::core::Require;

    constexpr FrameTime kStart{};
    constexpr FrameTime::duration kTick{1};
    constexpr FrameDemand kContinuous{.wantsFrame = true};

    // Use exact rational durations as the reference, independently of the pacer's tick math.
    template <int Hz>
    constexpr auto kPeriod =
        std::chrono::ceil<FrameTime::duration>(std::chrono::duration<int, std::ratio<1, Hz>>{1});

    void Check(FramePlan plan, bool due, std::optional<FrameTime> wake, const char* message)
    {
        Require(plan.frameDue == due && plan.wakeDeadline == wake, message);
    }

    template <typename Error, typename F> void ExpectFailure(F action, const char* message)
    {
        try
        {
            action();
        }
        catch (const Error&)
        {
            return;
        }
        throw std::runtime_error(message);
    }

    void CheckEarlyWakes()
    {
        constexpr auto kNext = kStart + kPeriod<60>;
        for (const bool moving : {false, true})
        {
            FramePacer pacer({});
            Check(pacer.Plan(kStart, kContinuous), true, kStart, "First frame delayed");
            Check(pacer.Plan(kStart, kContinuous), true, kStart, "Query consumed the first frame");
            pacer.OnFrameStarted(kStart);
            const auto done = kStart + 3ms;
            const auto next = pacer.Plan(done, kContinuous);
            Check(next, false, kNext, "Work time added to the frame period");
            Require(EventWaitTimeout(done, next.wakeDeadline) == kPeriod<60> - 3ms,
                    "Remaining wait lost the fractional millisecond");
            Require(EventWaitTimeoutMs(done, next.wakeDeadline) == 14u, "Wrong remaining wait");
            if (moving)
            {
                for (const auto elapsed : {6ms, 9ms, 12ms})
                {
                    Check(pacer.Plan(kStart + elapsed, kContinuous), false, kNext,
                          "An input wake moved the deadline");
                    Require(EventWaitTimeout(kStart + elapsed, next.wakeDeadline) ==
                                kPeriod<60> - elapsed,
                            "An input wake lost the remaining clock ticks");
                }
            }
            Check(pacer.Plan(kNext - kTick, kContinuous), false, kNext, "Rounded down at 60 Hz");
            Check(pacer.Plan(kNext, kContinuous), true, kNext, "Missed the first allowed tick");

            const auto late = kStart + 25ms;
            Check(pacer.Plan(late, kContinuous), true, late, "Late frame delayed");
            pacer.OnFrameStarted(late);
            Check(pacer.Plan(late, kContinuous), false, late + kPeriod<60>,
                  "Next period was not measured from the actual start");
        }
    }

    void CheckConfiguration()
    {
        constexpr FramePacerDesc kSlow{.targetHz = 30};
        constexpr FramePacerDesc kFast{.targetHz = 144};
        constexpr FramePacerDesc kUncapped{FramePacing::Uncapped, 0};
        FramePacer pacer(kSlow);
        pacer.OnFrameStarted(kStart);
        const auto now = kStart + 1ms;
        pacer.Configure(kSlow, now);
        Check(pacer.Plan(now, kContinuous), false, kStart + kPeriod<30>,
              "Reapplying the same rate reset pacing");

        for (const auto invalid :
             {FramePacerDesc{.targetHz = 0}, FramePacerDesc{static_cast<FramePacing>(-1), 60}})
        {
            ExpectFailure<std::invalid_argument>([&] { (void)FramePacer(invalid); },
                                                 "Invalid initial configuration accepted");
            ExpectFailure<std::invalid_argument>([&] { pacer.Configure(invalid, now); },
                                                 "Invalid rate change accepted");
            Check(pacer.Plan(now, kContinuous), false, kStart + kPeriod<30>,
                  "A failed change reset the deadline");
        }
        constexpr FrameTime::duration kSecond = 1s;
        if constexpr (kSecond.count() < std::numeric_limits<uint32_t>::max())
        {
            const auto tooFast = static_cast<uint32_t>(kSecond.count()) + 1u;
            ExpectFailure<std::invalid_argument>(
                [&] { pacer.Configure({.targetHz = tooFast}, now); }, "Sub-tick period accepted");
        }
        pacer.OnFrameStarted(kStart + 1s);
        Check(pacer.Plan(kStart + 1s, kContinuous), false, kStart + 1s + kPeriod<30>,
              "Failed configuration changed the rate");

        const auto change = kStart + 1s + 1ms;
        pacer.Configure(kFast, change);
        Check(pacer.Plan(change, kContinuous), true, change, "Rate change kept an old deadline");
        pacer.OnFrameStarted(change);
        Check(pacer.Plan(change, kContinuous), false, change + kPeriod<144>, "Wrong 144 Hz period");
        pacer.Configure(kUncapped, change);
        pacer.OnFrameStarted(change);
        Check(pacer.Plan(change, kContinuous), true, change, "Uncapped imposed a delay");
        pacer.Configure(kFast, change);
        pacer.OnFrameStarted(change);
        Check(pacer.Plan(change, kContinuous), false, change + kPeriod<144>,
              "Switching back did not restore pacing");
    }

    void CheckMaintenanceAndRetry()
    {
        FramePacer pacer({FramePacing::Uncapped});
        const auto retry = kStart + 12ms;
        const auto collect = kStart + 11ms;
        FrameDemand demand{true, retry, collect};
        for (const auto elapsed : {10000us, 10500us, 11000us})
        {
            Check(pacer.Plan(kStart + elapsed, demand), false, collect,
                  "Early wake postponed maintenance or bypassed backpressure");
        }
        demand.maintenanceDeadline.reset();
        Check(pacer.Plan(collect, demand), false, retry, "Maintenance shifted retry");
        Check(pacer.Plan(retry, demand), true, retry, "Retry was not released");
        demand.wantsFrame = false;
        Check(pacer.Plan(retry, demand), false, std::nullopt, "Idle retry kept the host awake");
        demand.maintenanceDeadline = retry + 1ms;
        Check(pacer.Plan(retry, demand), false, retry + 1ms, "Idle host lost maintenance");
        demand.maintenanceDeadline.reset();
        Check(pacer.Plan(retry, demand), false, std::nullopt, "Settled host still polls");

        pacer.Configure({}, retry);
        pacer.OnFrameStarted(retry);
        const auto next = retry + kPeriod<60>;
        demand = {true, next - 1ms, next - 2ms};
        Check(pacer.Plan(retry, demand), false, next - 2ms, "Pacing delayed maintenance");
        demand.maintenanceDeadline = next + 1ms;
        Check(pacer.Plan(retry, demand), false, next, "An early retry bypassed the rate cap");
        demand.retryNotBefore = next + 2ms;
        Check(pacer.Plan(next, demand), false, next + 1ms, "A later retry was ignored");
        demand.maintenanceDeadline = demand.retryNotBefore;
        Check(pacer.Plan(next + 2ms, demand), true, next + 2ms,
              "Simultaneous maintenance and frame deadlines lost a frame");
    }

    void CheckDemandAndReset()
    {
        FramePacer pacer({});
        FrameDemand demand;
        Check(pacer.Plan(kStart, demand), false, std::nullopt, "Idle startup scheduled a frame");
        demand.wantsFrame = true;
        Check(pacer.Plan(kStart, demand), true, kStart, "Redraw request ignored");
        // A busy slot leaves the redraw with the host. Further changes still need only one frame.
        demand.retryNotBefore = kStart + 2ms;
        Check(pacer.Plan(kStart + 1ms, demand), false, kStart + 2ms, "Retried a busy slot early");
        Check(pacer.Plan(kStart + 2ms, demand), true, kStart + 2ms, "Preflight consumed a frame");
        demand.retryNotBefore.reset();
        pacer.OnFrameStarted(kStart + 2ms);
        demand.wantsFrame = false;
        Check(pacer.Plan(kStart + 3ms, demand), false, std::nullopt,
              "Completed redraw still active");
        demand.wantsFrame = true;
        Check(pacer.Plan(kStart + 4ms, demand), false, kStart + 2ms + kPeriod<60>,
              "A new redraw bypassed the limit");
        pacer.Reset(kStart + 4ms);
        Check(pacer.Plan(kStart + 4ms, demand), true, kStart + 4ms, "Reset retained old pacing");

        const auto restored = kStart + 1h;
        pacer.Reset(restored);
        demand.retryNotBefore = restored + 5ms;
        demand.maintenanceDeadline = restored + 1ms;
        Check(pacer.Plan(restored, demand), false, restored + 1ms, "Reset lost host deadlines");
        Check(pacer.Plan(restored + 5ms, kContinuous), true, restored + 5ms, "Resume delayed");
        pacer.OnFrameStarted(restored + 5ms);
        Check(pacer.Plan(restored + 5ms, kContinuous), false, restored + 5ms + kPeriod<60>,
              "Resume allowed catch-up frames");
    }

    void CheckClockLimits()
    {
        FramePacer pacer({.targetHz = 1});
        Check(pacer.Plan(FrameTime::min(), kContinuous), true, FrameTime::min(),
              "First frame assumed a positive epoch");
        const auto lastStart = FrameTime::max() - 1s;
        pacer.OnFrameStarted(lastStart);
        Check(pacer.Plan(lastStart, kContinuous), false, FrameTime::max(),
              "Largest representable deadline rejected");
        ExpectFailure<std::overflow_error>([&] { pacer.OnFrameStarted(FrameTime::max()); },
                                           "Frame deadline overflow went undetected");
        Check(pacer.Plan(FrameTime::max(), kContinuous), true, FrameTime::max(),
              "Overflow damaged the previous plan");
        pacer.Configure({FramePacing::Uncapped}, FrameTime::max());
        pacer.OnFrameStarted(FrameTime::max());
        Check(pacer.Plan(FrameTime::max(), kContinuous), true, FrameTime::max(),
              "Uncapped attempted to advance the clock");
    }

    void CheckEventTimeouts()
    {
        Require(!EventWaitTimeout(kStart, std::nullopt) &&
                    EventWaitTimeout(kStart, kStart - kTick) == 0ns &&
                    EventWaitTimeout(kStart, kStart) == 0ns &&
                    EventWaitTimeout(kStart, kStart + kTick) == kTick,
                "Incorrect idle, expired or single-tick wait");
        Require(!EventWaitTimeoutMs(kStart, std::nullopt), "Idle wait should be indefinite");
        Require(EventWaitTimeoutMs(kStart, kStart - kTick) == 0u &&
                    EventWaitTimeoutMs(kStart, kStart) == 0u,
                "Expired deadline should skip waiting");
        Require(EventWaitTimeoutMs(kStart, kStart + kTick) == 1u, "Sub-ms wait rounded to zero");
        const auto deadline = kStart + 5ms;
        Require(EventWaitTimeoutMs(kStart, deadline) == 5u &&
                    EventWaitTimeoutMs(kStart + 2ms - kTick, deadline) == 4u &&
                    EventWaitTimeoutMs(kStart + 2ms, deadline) == 3u,
                "Early wake did not recompute the remaining wait");

        constexpr auto kMaxFiniteMs = std::numeric_limits<uint32_t>::max() - 1;
        const auto firstChunk = kStart + std::chrono::milliseconds{kMaxFiniteMs};
        Require(EventWaitTimeout(FrameTime::min(), FrameTime::max()) == firstChunk - kStart &&
                    EventWaitTimeout(kStart, firstChunk + kTick) == firstChunk - kStart &&
                    EventWaitTimeout(firstChunk, firstChunk + kTick) == kTick,
                "Precise wait overflowed or lost the final tick");
        Require(EventWaitTimeoutMs(kStart, firstChunk) == kMaxFiniteMs &&
                    EventWaitTimeoutMs(kStart, firstChunk + kTick) == kMaxFiniteMs &&
                    EventWaitTimeoutMs(firstChunk, firstChunk + kTick) == 1u,
                "Long wait did not split into finite chunks");
        Require(EventWaitTimeoutMs(FrameTime::min(), FrameTime::max()) == kMaxFiniteMs,
                "Full clock range overflowed");
    }
}

int main()
try
{
    CheckEarlyWakes();
    CheckConfiguration();
    CheckMaintenanceAndRetry();
    CheckDemandAndReset();
    CheckClockLimits();
    CheckEventTimeouts();
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << error.what() << '\n';
    return 1;
}
