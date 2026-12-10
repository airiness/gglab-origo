#include "ManualWindowFrame.h"

#include <origo/rhi/test/TestDevice.h>

#include <iostream>
#include <stdexcept>

namespace origo::sandbox::tests
{
    namespace
    {
        void Check(bool condition, const char* message)
        {
            if (!condition)
            {
                throw std::runtime_error(message);
            }
        }

        void CheckPresentRetry()
        {
            rhi::test::TestDevice fixture({}, true);
            auto& queue = fixture.GetDevice().GetGraphicsQueue();
            auto swapchain = fixture.MakeSwapchain({4, 4});
            ManualWindowFrame frame;

            fixture.RejectNextPresent();
            auto first = frame.Render(queue, swapchain, false, {});
            Check(!std::get<std::optional<rhi::PresentStatus>>(first) && frame.HasPending() &&
                      fixture.GetPresentAttempts() == 1 && fixture.GetLastSubmittedValue() == 1,
                  "present rejection lost the original submitted frame");
            fixture.RejectNextPresent();
            auto deferred = frame.Render(queue, swapchain, true, {});
            Check(!std::get<std::optional<rhi::PresentStatus>>(deferred) && frame.HasPending() &&
                      fixture.GetPresentAttempts() == 2 && fixture.GetSubmitAttempts() == 1,
                  "an unsettled presentation must allow only one retry and no new submission");
            fixture.InvalidateNextPresent();
            const auto settled = frame.Settle(swapchain);
            Check(std::get<std::optional<rhi::PresentStatus>>(settled) ==
                          rhi::PresentStatus::OutOfDate &&
                      !frame.HasPending() && fixture.GetPresentAttempts() == 3 &&
                      fixture.GetSubmitAttempts() == 1 &&
                      std::get<rhi::RebuildStatus>(swapchain.Rebuild({8, 8})) ==
                          rhi::RebuildStatus::Rebuilt,
                  "out-of-date retry must settle the original frame before rebuilding");
            Check(!std::move(swapchain).Shutdown() && !fixture.HasBackendViolations(),
                  "shutdown after present retry left active resources");
        }

        void CheckReturnRetry(bool rejectRecordedFrame)
        {
            rhi::test::TestDevice fixture({}, true);
            auto& queue = fixture.GetDevice().GetGraphicsQueue();
            auto swapchain = fixture.MakeSwapchain({4, 4});
            ManualWindowFrame frame;
            if (rejectRecordedFrame)
            {
                fixture.RejectNextSubmit();
            }
            else
            {
                fixture.FailNextBegin();
            }
            auto failed = frame.Render(queue, swapchain, false, {});
            Check(std::holds_alternative<rhi::RhiError>(failed) && frame.HasPending() &&
                      fixture.GetLastSubmittedValue() == 0,
                  "failed frame must retain its acquired image for shutdown");

            // Drive settlement with no further Render calls, as the host does when closing.
            fixture.RejectNextSubmit();
            auto rejected = frame.Settle(swapchain);
            Check(!std::get<std::optional<rhi::PresentStatus>>(rejected) && frame.HasPending() &&
                      fixture.GetLastSubmittedValue() == 0 && fixture.GetPresentAttempts() == 0,
                  "rejected return must retain the acquisition and its reserved batch");
            auto returned = frame.Settle(swapchain);
            Check(!std::get<std::optional<rhi::PresentStatus>>(returned) && frame.HasPending() &&
                      fixture.GetLastSubmittedValue() == 1 && fixture.GetPresentAttempts() == 0,
                  "successful return must produce exactly one cleanup point");
            fixture.RejectNextPresent();
            auto presentRejected = frame.Settle(swapchain);
            Check(!std::get<std::optional<rhi::PresentStatus>>(presentRejected) &&
                      frame.HasPending() && fixture.GetPresentAttempts() == 1,
                  "rejected cleanup presentation lost its image");
            const auto settled = frame.Settle(swapchain);
            Check(std::get<std::optional<rhi::PresentStatus>>(settled) ==
                          rhi::PresentStatus::Presented &&
                      !frame.HasPending() && fixture.GetLastSubmittedValue() == 1 &&
                      fixture.GetPresentAttempts() == 2,
                  "shutdown must present the original return without replaying it");
            Check(!std::move(swapchain).Shutdown() && !fixture.HasBackendViolations(),
                  "shutdown after image return left active resources");
        }
    }
}

int main()
{
    try
    {
        origo::sandbox::tests::CheckPresentRetry();
        origo::sandbox::tests::CheckReturnRetry(false);
        origo::sandbox::tests::CheckReturnRetry(true);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
