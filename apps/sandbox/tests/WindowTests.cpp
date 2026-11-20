#include "WindowTests.h"

#include "../CommandLine.h"
#include "../WindowHostSupport.h"

#include <iostream>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>

namespace origo::sandbox::tests
{
    namespace
    {
        ExitCode RunWindowCancelTest(rhi::WindowDevice& device, rhi::WindowExtent clientExtent,
                                     WindowCancelTest test)
        {
            // Run past the image and frame-slot counts so command pools and fences are reused.
            const auto count = test.after == WindowAfterCancel::Continue
                                   ? 2 * device.GetSwapchainInfo().imageCount + 2
                                   : 1u;
            unsigned retries = 0;
            for (uint32_t iteration = 0; iteration < count;)
            {
                if (!PumpMessages())
                {
                    std::cerr << "Window cancellation test interrupted.\n";
                    return ExitCode::Failure;
                }
                const auto acquired = device.AcquireImage();
                if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
                {
                    return PrintWindowError(*error);
                }
                if (const auto* status = std::get_if<rhi::WindowAcquireStatus>(&acquired))
                {
                    if (*status == rhi::WindowAcquireStatus::Retry && ++retries < 20)
                    {
                        continue;
                    }
                    std::cerr << "Window cancellation test could not acquire an image.\n";
                    return ExitCode::Failure;
                }
                retries = 0;
                const auto image = std::get<rhi::AcquiredWindowImage>(acquired);
                PrintAcquired(image);
                if (!std::holds_alternative<rhi::RhiError>(device.AcquireImage()) ||
                    !std::holds_alternative<rhi::RhiError>(device.RebuildSwapchain(clientExtent)))
                {
                    std::cerr << "Outstanding image did not block acquire and rebuild.\n";
                    return ExitCode::Failure;
                }

                // The CPU fixture depends on the reserved value, not on which batch signals it.
                // The backend tracks the command pool's GPU lifetime separately.
                struct TestRetirement
                {
                    uint64_t value;
                    std::unique_ptr<ClearColor> clearInput;
                };
                std::optional<TestRetirement> retirement;
                if (test.point == WindowCancelPoint::Recorded)
                {
                    auto clearInput = std::make_unique<ClearColor>(kRed);
                    const auto recorded = RecordOrCancel(device, image, *clearInput);
                    if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
                    {
                        return PrintWindowError(*error);
                    }
                    retirement.emplace(
                        TestRetirement{std::get<uint64_t>(recorded), std::move(clearInput)});
                    if (const auto wait = device.WaitForSubmittedGraphics(retirement->value);
                        !wait || wait->backendCode)
                    {
                        std::cerr << "Unsubmitted reservation was treated as a completion point.\n";
                        return ExitCode::Failure;
                    }
                    std::cout << "Cancel test after record: retirement fixture queued for reserved "
                                 "timeline "
                              << retirement->value << std::endl;
                }
                else
                {
                    if (!std::holds_alternative<rhi::RhiError>(device.SubmitAndPresent(image)))
                    {
                        std::cerr << "The device allowed a clear submit without a recording.\n";
                        return ExitCode::Failure;
                    }
                    std::cout << "Cancel test after acquire: no clear batch recorded" << std::endl;
                }

                const auto cancelled = CancelAndReport(device, image);
                if (const auto* error = std::get_if<rhi::RhiError>(&cancelled))
                {
                    return PrintWindowError(*error);
                }
                const auto& frame = std::get<rhi::WindowFrame>(cancelled);
                if ((retirement && frame.graphicsTimelineValue != retirement->value) ||
                    !std::holds_alternative<rhi::RhiError>(device.CancelAcquired(image)))
                {
                    std::cerr << "Cleanup changed the reservation or allowed a second return.\n";
                    return ExitCode::Failure;
                }
                if (const auto error = device.WaitForSubmittedGraphics(frame.graphicsTimelineValue))
                {
                    return PrintWindowError(*error);
                }
                if (retirement)
                {
                    retirement.reset();
                    std::cout << "Retirement fixture released at graphics timeline "
                              << frame.graphicsTimelineValue << std::endl;
                }
                ++iteration;
            }

            if (test.after == WindowAfterCancel::Rebuild)
            {
                const auto rebuilt = device.RebuildSwapchain(clientExtent);
                if (const auto* error = std::get_if<rhi::RhiError>(&rebuilt))
                {
                    return PrintWindowError(*error);
                }
                if (std::get<rhi::SwapchainRebuildStatus>(rebuilt) !=
                    rhi::SwapchainRebuildStatus::Rebuilt)
                {
                    std::cerr << "Window cancellation test could not rebuild the swapchain.\n";
                    return ExitCode::Failure;
                }
                PrintSwapchain(device.GetSwapchainInfo());
            }
            std::cout << "Window cancellation test passed: " << count << " cleanup submissions"
                      << std::endl;
            return ExitCode::Success;
        }

        ExitCode ReportFaultTestStop(rhi::WindowDevice& device, rhi::AcquiredWindowImage image,
                                     const rhi::RhiError& error, std::string_view expectedOperation)
        {
            PrintWindowError(error);
            const auto stopped = [](const auto& result)
            {
                const auto* error = std::get_if<rhi::RhiError>(&result);
                return error && !error->backendCode &&
                       error->message == "the window presentation path has stopped";
            };
            if (error.backendCode && error.operation == expectedOperation &&
                stopped(device.AcquireImage()) && stopped(device.SubmitAndPresent(image)) &&
                stopped(device.CancelAcquired(image)))
            {
                std::cout
                    << "Fault test stopped as expected; further acquire, submit and cleanup blocked"
                    << std::endl;
            }
            return ExitCode::Failure;
        }

        ExitCode RunWindowFaultTest(rhi::WindowDevice& device, rhi::WindowFaultTest test)
        {
            using Test = rhi::WindowFaultTest;
            for (uint64_t value = 1; value <= 2; ++value)
            {
                if (!PumpMessages())
                {
                    std::cerr << "Window fault test interrupted.\n";
                    return ExitCode::Failure;
                }
                const auto acquired = device.AcquireImage();
                if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
                {
                    return PrintWindowError(*error);
                }
                const auto* image = std::get_if<rhi::AcquiredWindowImage>(&acquired);
                if (!image)
                {
                    std::cerr << "Window fault test could not acquire an image.\n";
                    return ExitCode::Failure;
                }
                PrintAcquired(*image);
                const auto recorded = RecordOrCancel(device, *image, value == 1 ? kRed : kCyan);
                if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
                {
                    return PrintWindowError(*error);
                }
                const bool target = value == 2;
                const bool cleanup =
                    target && (test == Test::CleanupNotEnqueued || test == Test::CleanupExhausted);
                const bool expectSubmitStop =
                    target && (test == Test::DeviceLost || test == Test::CleanupExhausted);
                const bool expectWaitStop = target && test == Test::WaitExhausted;
                const auto submitted =
                    cleanup ? CancelAndReport(device, *image) : device.SubmitAndPresent(*image);
                if (const auto* error = std::get_if<rhi::RhiError>(&submitted))
                {
                    return expectSubmitStop
                               ? ReportFaultTestStop(device, *image, *error, "vkQueueSubmit2")
                               : PrintWindowError(*error);
                }
                const auto& frame = std::get<rhi::WindowFrame>(submitted);
                if (frame.status == rhi::WindowFrameStatus::OutOfDate || expectSubmitStop ||
                    frame.graphicsTimelineValue != std::get<uint64_t>(recorded) ||
                    frame.graphicsTimelineValue != value)
                {
                    std::cerr << "Unexpected submit or present outcome during window fault test.\n";
                    return ExitCode::Failure;
                }
                std::cout << "Fault test: submitted timeline " << value << "; present accepted"
                          << std::endl;
                if (auto error = device.WaitForSubmittedGraphics(value))
                {
                    return expectWaitStop
                               ? ReportFaultTestStop(device, *image, *error, "vkWaitSemaphores")
                               : PrintWindowError(*error);
                }
                if (expectWaitStop)
                {
                    std::cerr
                        << "Window fault test did not stop after the wait budget was exhausted.\n";
                    return ExitCode::Failure;
                }
                std::cout << "Fault test: confirmed timeline " << value << std::endl;
            }
            std::cout << "Window fault test recovered" << std::endl;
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
            return [fault](rhi::WindowDevice& device, rhi::WindowExtent)
            { return WindowScriptResult{RunWindowFaultTest(device, fault), WindowLoopMode::Skip}; };
        }
        if (options.cancelTest)
        {
            return [test = *options.cancelTest](rhi::WindowDevice& device,
                                                rhi::WindowExtent clientExtent)
            {
                const auto loopMode = test.after == WindowAfterCancel::Close
                                          ? WindowLoopMode::Skip
                                          : WindowLoopMode::ExitAfterCyan;
                return WindowScriptResult{RunWindowCancelTest(device, clientExtent, test),
                                          loopMode};
            };
        }
        if (shutdownOnly)
        {
            // The device injects this fault at shutdown, after normal red and cyan frames.
            return [](rhi::WindowDevice&, rhi::WindowExtent)
            { return WindowScriptResult{ExitCode::Success, WindowLoopMode::ExitAfterCyan}; };
        }
        return {};
    }
}
