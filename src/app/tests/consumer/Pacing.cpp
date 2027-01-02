#include <origo/app/FramePacer.h>

#include <cstdio>
#include <stdexcept>

namespace
{
    using namespace origo::app;

    bool Check(const char* name, FramePlan plan, bool due, std::optional<FrameTime> wake)
    {
        if (plan.frameDue != due || plan.wakeDeadline != wake)
        {
            std::fprintf(stderr, "Unexpected frame plan for %s\n", name);
            return false;
        }
        return true;
    }
}

int main()
{
    using namespace std::chrono_literals;
    using namespace origo::app;
    constexpr FrameTime kStart{1s};
    constexpr FrameDemand kRequest{.wantsFrame = true};
    FramePacer pacer({.targetHz = 50});
    if (!Check("first request", pacer.Plan(kStart, kRequest), true, kStart))
    {
        return 1;
    }
    pacer.OnFrameStarted(kStart);
    const FrameDemand retry{.wantsFrame = true, .retryNotBefore = kStart + 35ms};
    const FrameDemand upkeep{.maintenanceDeadline = kStart + 25ms};
    if (!Check("early wake", pacer.Plan(kStart + 19ms, kRequest), false, kStart + 20ms) ||
        !Check("next frame", pacer.Plan(kStart + 20ms, kRequest), true, kStart + 20ms) ||
        !Check("idle", pacer.Plan(kStart + 20ms, {}), false, std::nullopt) ||
        !Check("retry", pacer.Plan(kStart + 20ms, retry), false, kStart + 35ms) ||
        !Check("maintenance", pacer.Plan(kStart + 20ms, upkeep), false, kStart + 25ms))
    {
        return 1;
    }
    try
    {
        pacer.Configure({.targetHz = 0}, kStart);
        std::fputs("Accepted a zero frame rate\n", stderr);
        return 1;
    }
    catch (const std::invalid_argument&)
    {
    }
    std::puts("FramePacer: first, wait, due, idle, retry, maintenance and invalid rate passed");
    return 0;
}
