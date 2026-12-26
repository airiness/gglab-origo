#include <origo/capture/Submission.h>
#include <origo/core/Require.h>

#include <iostream>

namespace
{
    using namespace origo::capture;
    using origo::core::Require;

    void CheckSubmissions()
    {
        constexpr uint64_t run = 81;
        constexpr Publication a{7, 12, 99}, b{7, 13, 99}, c{7, 14, 100};
        constexpr TimingSource stamp{3, 1, 6, 2};
        constexpr GraphId first{run, 1, 2, 3, 10}, second{run, 6, 7, 8, 12};
        constexpr GraphId output{run, 1, 4, 5, 11}, last{run, 9, 10, 11, 13};
        constexpr GraphId failed{run, 9, 12, 13, 14};
        Submission x{{first, stamp}, 4, a, Delivery::Pending};
        Submission y{{second, stamp}, 5, b, Delivery::Pending};
        Submission z{{last}, 6, c, Delivery::BudgetFull};
        Require(x.BindOutput({output, stamp}, 10, 4, true) &&
                    x.Present(output, Presentation::Presented),
                "missing first output");
        Require(!y.BindOutput({output}, 10, 4, true) && !y.output,
                "latest output attached to a skipped view");
        Require(!z.BindOutput({failed}, 10, 6, true) && !z.BindOutput({failed}, 13, 4, true) &&
                    z.BindOutput({failed}, 13, 6, true) &&
                    !z.Present(output, Presentation::Failed) &&
                    z.Present(failed, Presentation::Failed) &&
                    !z.Present(failed, Presentation::Presented),
                "output did not match its actual producer or settled twice");
        Require(!y.DeliverWork(a, 12, WorkCounts{25, 8}) &&
                    !y.DeliverWork(a, 10, WorkCounts{25, 8}) &&
                    !y.DeliverWork(b, 10, WorkCounts{25, 8}) &&
                    !z.DeliverWork(c, 13, WorkCounts{25, 8}),
                "revision, point or budget substituted for a submitted observation");
        auto foreign = first;
        ++foreign.run;
        auto wrongGeneration = stamp;
        ++wrongGeneration.generation;
        Require(!x.DeliverTiming(foreign, stamp, 1) &&
                    !x.DeliverTiming(first, wrongGeneration, 1) &&
                    !x.DeliverTiming(second, stamp, 1) && !y.DeliverTiming(output, stamp, 1),
                "foreign timing accepted");
        Require(y.DeliverWork(b, 12, WorkCounts{17, 8}) && x.DeliverTiming(output, stamp, 30) &&
                    x.DeliverTiming(first, stamp, 20) &&
                    y.DeliverTiming(second, stamp, std::nullopt) &&
                    x.DeliverWork(a, 10, WorkCounts{25, 8}) && !x.DeliverTiming(first, stamp, 40) &&
                    !y.DeliverWork(b, 12, {}) && !x.Pending() && !y.Pending() && !z.Pending(),
                "out-of-order delivery or duplicate");
        Require(x.counts->requested == 25 && y.counts->requested == 17 &&
                    x.primary.nanoseconds == 20 && x.output->nanoseconds == 30 &&
                    y.primary.timing == Delivery::Failed && !y.primary.nanoseconds && !y.output &&
                    y.presentation == Presentation::None && !z.counts &&
                    z.work == Delivery::BudgetFull && z.output->id == failed &&
                    z.presentation == Presentation::Failed,
                "late evidence changed the wrong operation");

        Submission independent{{first}, 4};
        Require(!independent.publication && !independent.DeliverWork(a, 10, {}) &&
                    independent.BindOutput({output}, 10, 4, false) &&
                    independent.presentation == Presentation::Offscreen && !independent.Pending(),
                "independent graph invented a scene or presentation");
    }
}

int main()
{
    try
    {
        CheckSubmissions();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
