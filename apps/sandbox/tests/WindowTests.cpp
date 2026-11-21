#include "WindowTests.h"

#include "../CommandLine.h"
#include "../WindowHostSupport.h"

#include <iostream>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

namespace origo::sandbox::tests
{
    namespace
    {
        using SubmitResult =
            std::variant<rhi::SubmittedImage, rhi::ImageNotEnqueued, rhi::RhiError>;
        using CancelResult = std::variant<rhi::ReturnedImage, rhi::ReleasedImage,
                                          rhi::CancelNotEnqueued, rhi::RhiError>;
        using PresentResult =
            std::variant<rhi::PresentStatus, rhi::PresentNotEnqueued, rhi::RhiError>;

        constexpr unsigned kAcquireAttempts = 20;
        constexpr unsigned kFaultAttempts = 2;

        static_assert(!std::is_constructible_v<
                      rhi::Texture,
                      decltype(std::move(std::declval<rhi::AcquiredImage&>().GetTexture()))>);

        // Retries an acquire that found no image in time.
        std::variant<rhi::AcquiredImage, rhi::RhiError> AcquireImage(rhi::Swapchain& swapchain,
                                                                     const char* test)
        {
            for (unsigned attempt = 0; attempt < kAcquireAttempts; ++attempt)
            {
                if (!PumpMessages())
                {
                    return rhi::RhiError{test, "the window was closed", {}};
                }
                auto acquired = swapchain.Acquire(kAcquireTimeoutNs);
                if (auto* image = std::get_if<rhi::AcquiredImage>(&acquired))
                {
                    PrintAcquired(*image);
                    return std::move(*image);
                }
                if (auto* error = std::get_if<rhi::RhiError>(&acquired))
                {
                    return std::move(*error);
                }
                if (std::get<rhi::AcquireStatus>(acquired) == rhi::AcquireStatus::OutOfDate)
                {
                    return rhi::RhiError{test, "the swapchain is out of date", {}};
                }
            }
            return rhi::RhiError{test, "no swapchain image became available", {}};
        }

        std::optional<rhi::RhiError> WaitForPoint(rhi::Queue& queue, rhi::SyncPoint point)
        {
            const auto waited = queue.Wait(point, kFrameWaitNs);
            if (const auto* error = std::get_if<rhi::RhiError>(&waited))
            {
                return *error;
            }
            if (std::get<rhi::CompletionStatus>(waited) != rhi::CompletionStatus::Completed)
            {
                return rhi::RhiError{
                    "wait for graphics", "the submitted point did not complete", {}};
            }
            return {};
        }

        std::optional<rhi::RhiError> CheckIncompleteSubmission(rhi::Queue& queue,
                                                               rhi::AcquiredImage& image)
        {
            auto begun = queue.Begin();
            if (auto* error = std::get_if<rhi::RhiError>(&begun))
            {
                return std::move(*error);
            }
            auto& list = std::get<rhi::CommandList>(begun);
            const auto empty = queue.Submit(std::move(list), std::move(image));
            if (!IsUsageError(std::get_if<rhi::RhiError>(&empty)))
            {
                return rhi::RhiError{
                    "window cancellation test", "an empty list produced a presentable image", {}};
            }

            using rhi::Access;
            using rhi::ImageLayout;
            using rhi::PipelineStage;
            constexpr rhi::AccessScope acquireOrder{PipelineStage::ColorAttachmentOutput,
                                                    Access::None};
            constexpr rhi::AccessScope colorWrite{PipelineStage::ColorAttachmentOutput,
                                                  Access::ColorAttachmentWrite};
            if (auto error = list.Barrier(image.GetTexture(),
                                          {ImageLayout::Undefined, ImageLayout::ColorAttachment,
                                           acquireOrder, colorWrite}))
            {
                return error;
            }
            const auto unfinished = queue.Submit(std::move(list), std::move(image));
            if (!IsUsageError(std::get_if<rhi::RhiError>(&unfinished)))
            {
                return rhi::RhiError{"window cancellation test",
                                     "a list without a Present layout was submitted",
                                     {}};
            }
            return {};
        }

        ExitCode RunWindowCancelTest(WindowContext& window, WindowCancelTest test)
        {
            auto& queue = window.queue;
            auto& swapchain = window.swapchain;
            // Run past the image and frame-slot counts so command storage and acquire
            // objects are reused.
            const auto count = test.after == WindowAfterCancel::Continue
                                   ? 2 * swapchain.GetInfo().imageCount + 2
                                   : 1u;
            uint64_t lastValue = 0;
            for (uint32_t iteration = 0; iteration < count; ++iteration)
            {
                auto acquired = AcquireImage(swapchain, "window cancellation test");
                if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
                {
                    return PrintWindowError(*error);
                }
                auto& image = std::get<rhi::AcquiredImage>(acquired);
                const auto second = swapchain.Acquire(0);
                const auto rebuilt = swapchain.Rebuild(window.clientExtent);
                if (!IsUsageError(std::get_if<rhi::RhiError>(&second)) ||
                    !IsUsageError(std::get_if<rhi::RhiError>(&rebuilt)))
                {
                    std::cerr << "Outstanding image did not block acquire and rebuild.\n";
                    return ExitCode::Failure;
                }

                std::optional<CancelResult> cancelled;
                if (test.point == WindowCancelPoint::Recorded)
                {
                    if (iteration == 0)
                    {
                        if (const auto error = CheckIncompleteSubmission(queue, image))
                        {
                            return PrintWindowError(*error);
                        }
                    }
                    auto recorded = RecordFrame(queue, image, kRed);
                    if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
                    {
                        return PrintWindowError(*error);
                    }
                    std::cout << "Cancel test after record: returning the image with the recorded "
                                 "list"
                              << std::endl;
                    cancelled.emplace(swapchain.CancelAcquired(
                        std::move(image), std::get<rhi::CommandList>(std::move(recorded))));
                }
                else
                {
                    std::cout << "Cancel test after acquire: no command list recorded" << std::endl;
                    cancelled.emplace(swapchain.CancelAcquired(std::move(image)));
                }
                if (const auto* error = std::get_if<rhi::RhiError>(&*cancelled))
                {
                    return PrintWindowError(*error);
                }
                if (const auto* failed = std::get_if<rhi::CancelNotEnqueued>(&*cancelled))
                {
                    return PrintWindowError(failed->error);
                }
                auto* returned = std::get_if<rhi::ReturnedImage>(&*cancelled);
                if (!returned)
                {
                    std::cerr << "Vulkan released an acquired image without a return submission.\n";
                    return ExitCode::Failure;
                }
                // A recorded list keeps its reservation; otherwise the return reserves the next
                // value. Either way it follows the last completed point.
                const auto record = DescribeImage(returned->image, returned->point);
                // The moved-from token no longer names the image.
                const auto repeated = swapchain.CancelAcquired(std::move(image));
                if (record.timelineValue != lastValue + 1 ||
                    !IsUsageError(std::get_if<rhi::RhiError>(&repeated)))
                {
                    std::cerr << "Cleanup changed the reservation or allowed a second return.\n";
                    return ExitCode::Failure;
                }

                const auto presented = swapchain.Present(std::move(returned->image));
                if (const auto* failed = std::get_if<rhi::PresentNotEnqueued>(&presented))
                {
                    return PrintWindowError(failed->error);
                }
                if (const auto* error = std::get_if<rhi::RhiError>(&presented))
                {
                    return PrintWindowError(*error);
                }
                PrintReturned(record, std::get<rhi::PresentStatus>(presented));
                if (const auto error = WaitForPoint(queue, returned->point))
                {
                    return PrintWindowError(*error);
                }
                lastValue = record.timelineValue;
            }

            if (test.after == WindowAfterCancel::Rebuild)
            {
                const auto rebuilt = swapchain.Rebuild(window.clientExtent);
                if (const auto* error = std::get_if<rhi::RhiError>(&rebuilt))
                {
                    return PrintWindowError(*error);
                }
                if (std::get<rhi::RebuildStatus>(rebuilt) != rhi::RebuildStatus::Rebuilt)
                {
                    std::cerr << "Window cancellation test could not rebuild the swapchain.\n";
                    return ExitCode::Failure;
                }
                PrintSwapchain(swapchain.GetInfo());
            }
            std::cout << "Window cancellation test passed: " << count << " cleanup submissions"
                      << std::endl;
            return ExitCode::Success;
        }

        std::optional<rhi::SubmittedImage> TakeSubmitted(SubmitResult&& result)
        {
            if (auto* submitted = std::get_if<rhi::SubmittedImage>(&result))
            {
                return std::move(*submitted);
            }
            if (const auto* failed = std::get_if<rhi::ImageNotEnqueued>(&result))
            {
                PrintWindowError(failed->error);
            }
            else
            {
                PrintWindowError(std::get<rhi::RhiError>(result));
            }
            return {};
        }

        // A definite not-enqueued result hands back the list and image with the same
        // reservation, so the test submits them once more.
        std::optional<rhi::SubmittedImage>
        SubmitForFaultTest(rhi::Queue& queue, rhi::CommandList&& list, rhi::AcquiredImage&& image)
        {
            auto submitted = queue.Submit(std::move(list), std::move(image));
            auto* failed = std::get_if<rhi::ImageNotEnqueued>(&submitted);
            if (!failed)
            {
                return TakeSubmitted(std::move(submitted));
            }
            PrintWindowError(failed->error);
            std::cout << "Fault test: submit not enqueued; submitting the same list and image again"
                      << std::endl;
            return TakeSubmitted(queue.Submit(std::move(failed->list), std::move(failed->image)));
        }

        std::optional<rhi::SubmittedImage> TakeReturned(CancelResult&& result)
        {
            if (auto* returned = std::get_if<rhi::ReturnedImage>(&result))
            {
                return rhi::SubmittedImage{returned->point, std::move(returned->image)};
            }
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                PrintWindowError(*error);
            }
            else
            {
                std::cerr << "Vulkan released an acquired image without a return submission.\n";
            }
            return {};
        }

        // Retries a return that was definitely not enqueued, then gives up and leaves the
        // image for shutdown to report.
        std::optional<rhi::SubmittedImage> ReturnForFaultTest(rhi::Swapchain& swapchain,
                                                              rhi::CommandList&& list,
                                                              rhi::AcquiredImage&& image)
        {
            std::cout << "Fault test: returning the image with the recorded list" << std::endl;
            auto returned = swapchain.CancelAcquired(std::move(image), std::move(list));
            auto* failed = std::get_if<rhi::CancelNotEnqueued>(&returned);
            if (!failed)
            {
                return TakeReturned(std::move(returned));
            }
            PrintWindowError(failed->error);
            std::cout << "Fault test: image return not enqueued; returning the same image and "
                         "list again"
                      << std::endl;
            auto retried =
                swapchain.CancelAcquired(std::move(failed->image), std::move(failed->list));
            if (const auto* again = std::get_if<rhi::CancelNotEnqueued>(&retried))
            {
                PrintWindowError(again->error);
                std::cout << "Fault test gave up returning the image after " << kFaultAttempts
                          << " attempts" << std::endl;
                return {};
            }
            return TakeReturned(std::move(retried));
        }

        std::optional<rhi::PresentStatus> TakePresented(PresentResult&& result)
        {
            if (const auto* status = std::get_if<rhi::PresentStatus>(&result))
            {
                return *status;
            }
            if (const auto* failed = std::get_if<rhi::PresentNotEnqueued>(&result))
            {
                PrintWindowError(failed->error);
            }
            else
            {
                PrintWindowError(std::get<rhi::RhiError>(result));
            }
            return {};
        }

        // A definite not-enqueued present keeps the image's point, so only the present repeats.
        std::optional<rhi::PresentStatus> PresentForFaultTest(rhi::Swapchain& swapchain,
                                                              rhi::PresentableImage&& image)
        {
            auto presented = swapchain.Present(std::move(image));
            auto* failed = std::get_if<rhi::PresentNotEnqueued>(&presented);
            if (!failed)
            {
                return TakePresented(std::move(presented));
            }
            PrintWindowError(failed->error);
            std::cout << "Fault test: present not enqueued; presenting the same image again"
                      << std::endl;
            return TakePresented(swapchain.Present(std::move(failed->image)));
        }

        // A timeout leaves the device usable, so the test waits once more before giving up.
        bool WaitForFaultTest(rhi::Queue& queue, rhi::SyncPoint point)
        {
            for (unsigned attempt = 0; attempt < kFaultAttempts; ++attempt)
            {
                const auto waited = queue.Wait(point, kFrameWaitNs);
                if (const auto* error = std::get_if<rhi::RhiError>(&waited))
                {
                    PrintWindowError(*error);
                    return false;
                }
                if (std::get<rhi::CompletionStatus>(waited) == rhi::CompletionStatus::Completed)
                {
                    return true;
                }
                std::cout << "Fault test: wait for timeline " << point.GetValue() << " timed out"
                          << std::endl;
            }
            std::cout << "Fault test gave up waiting after " << kFaultAttempts << " timeouts"
                      << std::endl;
            return false;
        }

        void ReportDeviceFault(rhi::Queue& queue, rhi::Swapchain& swapchain)
        {
            const auto acquired = swapchain.Acquire(0);
            const auto begun = queue.Begin();
            const auto lost = [](const rhi::RhiError* error)
            { return error && error->kind == rhi::RhiErrorKind::DeviceLost; };
            if (lost(std::get_if<rhi::RhiError>(&acquired)) &&
                lost(std::get_if<rhi::RhiError>(&begun)))
            {
                std::cout << "Fault test stopped: the device fault blocks further acquire and "
                             "begin"
                          << std::endl;
            }
        }

        // The first frame warms up; the device's fault plan targets the second.
        ExitCode RunWindowFaultTest(WindowContext& window, rhi::WindowFaultTest test)
        {
            using Test = rhi::WindowFaultTest;
            auto& queue = window.queue;
            auto& swapchain = window.swapchain;
            for (uint64_t frame = 1; frame <= 2; ++frame)
            {
                const bool target = frame == 2;
                auto acquired = AcquireImage(swapchain, "window fault test");
                if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
                {
                    return PrintWindowError(*error);
                }
                auto& image = std::get<rhi::AcquiredImage>(acquired);
                auto recorded = RecordFrame(queue, image, target ? kCyan : kRed);
                if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
                {
                    return PrintWindowError(*error);
                }
                auto& list = std::get<rhi::CommandList>(recorded);
                const bool cleanup =
                    target && (test == Test::CleanupNotEnqueued || test == Test::CleanupExhausted ||
                               test == Test::CleanupPresentNotEnqueued);
                auto submitted =
                    cleanup ? ReturnForFaultTest(swapchain, std::move(list), std::move(image))
                            : SubmitForFaultTest(queue, std::move(list), std::move(image));
                if (!submitted)
                {
                    if (target && test == Test::DeviceLost)
                    {
                        ReportDeviceFault(queue, swapchain);
                    }
                    return ExitCode::Failure;
                }
                auto& [point, presentable] = *submitted;
                if (point.GetValue() != frame)
                {
                    std::cerr << "The fault test frame did not keep its reserved timeline value.\n";
                    return ExitCode::Failure;
                }
                const auto record = DescribeImage(presentable, point);
                const auto status = PresentForFaultTest(swapchain, std::move(presentable));
                if (!status)
                {
                    return ExitCode::Failure;
                }
                if (*status == rhi::PresentStatus::OutOfDate)
                {
                    std::cerr << "The swapchain went out of date during the window fault test.\n";
                    return ExitCode::Failure;
                }
                if (cleanup)
                {
                    PrintReturned(record, *status);
                }
                else
                {
                    PrintPresented(target ? "cyan" : "red", record);
                }
                std::cout << "Fault test: submitted timeline " << frame << "; present accepted"
                          << std::endl;
                if (!WaitForFaultTest(queue, point))
                {
                    return ExitCode::Failure;
                }
                std::cout << "Fault test: confirmed timeline " << frame << std::endl;
            }
            std::cout << "Window fault test recovered" << std::endl;
            return ExitCode::Success;
        }

        // Generations 1 and 2 each queue one present and are replaced before acquiring again,
        // so both wait for evidence from generation 3.
        ExitCode RunRebuildChainTest(WindowContext& window)
        {
            FrameSlots slots;
            for (unsigned presented = 0; presented < 2;)
            {
                if (!PumpMessages())
                {
                    std::cerr << "Rebuild chain test interrupted.\n";
                    return ExitCode::Failure;
                }
                const auto frame = RunFrame(window.queue, window.swapchain, slots, false);
                if (const auto* error = std::get_if<rhi::RhiError>(&frame))
                {
                    return PrintWindowError(*error);
                }
                const auto outcome = std::get<FrameOutcome>(frame);
                if (outcome == FrameOutcome::Retry)
                {
                    continue;
                }
                if (outcome == FrameOutcome::Rebuild)
                {
                    std::cerr << "Rebuild chain test: generation "
                              << window.swapchain.GetInfo().generation
                              << " went out of date before its present was queued.\n";
                    return ExitCode::Failure;
                }
                const auto rebuilt = window.swapchain.Rebuild(window.clientExtent);
                if (const auto* error = std::get_if<rhi::RhiError>(&rebuilt))
                {
                    return PrintWindowError(*error);
                }
                if (std::get<rhi::RebuildStatus>(rebuilt) != rhi::RebuildStatus::Rebuilt)
                {
                    std::cerr << "Rebuild chain test could not rebuild the swapchain.\n";
                    return ExitCode::Failure;
                }
                PrintSwapchain(window.swapchain.GetInfo());
                ++presented;
            }
            std::cout << "Rebuild chain test: generations 1 and 2 presented once before "
                         "rebuilding to generation 3"
                      << std::endl;
            return ExitCode::Success;
        }
    }

    WindowScript SelectWindowTest(const WindowOptions& options)
    {
        using Test = rhi::WindowFaultTest;
        const auto fault = options.faultTest;
        const bool shutdownOnly =
            fault == Test::ShutdownWaitTimeout || fault == Test::ShutdownDeviceLost;
        if (fault != Test::None && !shutdownOnly)
        {
            return [fault](WindowContext& window)
            { return WindowScriptResult{RunWindowFaultTest(window, fault), WindowLoopMode::Skip}; };
        }
        if (options.cancelTest)
        {
            return [test = *options.cancelTest](WindowContext& window)
            {
                const auto loopMode = test.after == WindowAfterCancel::Close
                                          ? WindowLoopMode::Skip
                                          : WindowLoopMode::ExitAfterCyan;
                return WindowScriptResult{RunWindowCancelTest(window, test), loopMode};
            };
        }
        if (options.rebuildChainTest)
        {
            return [](WindowContext& window)
            {
                return WindowScriptResult{RunRebuildChainTest(window),
                                          WindowLoopMode::ExitAfterCyan};
            };
        }
        if (shutdownOnly)
        {
            // The device injects this fault at shutdown, after normal red and cyan frames.
            return [](WindowContext&)
            { return WindowScriptResult{ExitCode::Success, WindowLoopMode::ExitAfterCyan}; };
        }
        return {};
    }
}
