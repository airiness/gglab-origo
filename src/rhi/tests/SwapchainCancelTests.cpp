#include "SwapchainCancelTests.h"

#include "SwapchainTestSupport.h"

#include <iostream>
#include <optional>
#include <utility>
#include <variant>

namespace origo::rhi::tests
{
    namespace
    {
        using CancelResult =
            std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>;

        const char* GetPresentStatusName(PresentStatus status)
        {
            switch (status)
            {
            case PresentStatus::Presented:
                return "accepted";
            case PresentStatus::Suboptimal:
                return "suboptimal";
            case PresentStatus::OutOfDate:
                return "out of date";
            }
            return "unknown";
        }

        void PrintReturned(const ImageRecord& image, PresentStatus status)
        {
            std::cout << "cleanup: acquisition " << image.acquisition << ", generation "
                      << image.generation << ", image " << image.index << ", graphics timeline "
                      << image.timelineValue << ", present " << GetPresentStatusName(status)
                      << std::endl;
        }

        // A rejected submission leaves the list and image with the caller, so the list that was
        // rejected empty and then unfinished is completed and used.
        std::variant<CommandList, RhiError> RecordAfterIncompleteSubmissions(Queue& queue,
                                                                             AcquiredImage& image)
        {
            auto begun = queue.Begin();
            if (auto* error = std::get_if<RhiError>(&begun))
            {
                return std::move(*error);
            }
            auto& list = std::get<CommandList>(begun);
            const auto empty = queue.Submit(std::move(list), std::move(image));
            if (!IsUsageError(std::get_if<RhiError>(&empty)))
            {
                return RhiError{
                    "window cancellation test", "an empty list produced a presentable image", {}};
            }

            const auto& texture = image.GetTexture();
            if (auto error = BeginColorTarget(list, texture))
            {
                return std::move(*error);
            }
            const auto unfinished = queue.Submit(std::move(list), std::move(image));
            if (!IsUsageError(std::get_if<RhiError>(&unfinished)))
            {
                return RhiError{"window cancellation test",
                                "a list without a Present layout was submitted",
                                {}};
            }
            if (auto error = FinishClear(list, texture, kRed))
            {
                return std::move(*error);
            }
            std::cout << "Incomplete submissions rejected; completing the same list and image"
                      << std::endl;
            return std::move(list);
        }

        ExitCode RunCancellation(WindowContext& window, WindowCancelTest test)
        {
            auto& queue = window.queue;
            auto& swapchain = window.swapchain;
            // Run past the image and frame-slot counts so command storage and acquire
            // objects are reused.
            const auto count = test.after == WindowAfterCancel::Continue
                                   ? 2 * swapchain.GetInfo().imageCount + 2
                                   : 1u;
            uint64_t lastValue = 0;
            std::optional<uint32_t> releasedIndex;
            for (uint32_t iteration = 0; iteration < count; ++iteration)
            {
                auto acquired = AcquireImage(swapchain, "window cancellation test");
                if (const auto* error = std::get_if<RhiError>(&acquired))
                {
                    return PrintWindowError(*error);
                }
                auto& image = std::get<AcquiredImage>(acquired);
                if (releasedIndex && *releasedIndex != image.GetImageIndex())
                {
                    std::cerr << "DXGI advanced the back buffer after cancellation.\n";
                    return ExitCode::Failure;
                }
                const auto second = swapchain.Acquire(0);
                const auto rebuilt = swapchain.Rebuild(kClientExtent);
                if (!IsUsageError(std::get_if<RhiError>(&second)) ||
                    !IsUsageError(std::get_if<RhiError>(&rebuilt)))
                {
                    std::cerr << "Outstanding image did not block acquire and rebuild.\n";
                    return ExitCode::Failure;
                }

                std::optional<CancelResult> cancelled;
                if (test.point == WindowCancelPoint::Recorded)
                {
                    auto recorded = iteration == 0 ? RecordAfterIncompleteSubmissions(queue, image)
                                                   : RecordFrame(queue, image, kRed);
                    if (const auto* error = std::get_if<RhiError>(&recorded))
                    {
                        return PrintWindowError(*error);
                    }
                    if (window.backend == BackendKind::D3D12)
                    {
                        const auto missingList = swapchain.CancelAcquired(std::move(image));
                        if (!IsUsageError(std::get_if<RhiError>(&missingList)))
                        {
                            std::cerr
                                << "DXGI released an image still referenced by the pending list.\n";
                            return ExitCode::Failure;
                        }
                    }
                    std::cout << "Cancel test after record: returning the image with the recorded "
                                 "list"
                              << std::endl;
                    cancelled.emplace(swapchain.CancelAcquired(
                        std::move(image), std::get<CommandList>(std::move(recorded))));
                }
                else
                {
                    std::cout << "Cancel test after acquire: no command list recorded" << std::endl;
                    cancelled.emplace(swapchain.CancelAcquired(std::move(image)));
                }
                if (const auto* error = std::get_if<RhiError>(&*cancelled))
                {
                    return PrintWindowError(*error);
                }
                if (const auto* failed = std::get_if<CancelNotEnqueued>(&*cancelled))
                {
                    return PrintWindowError(failed->error);
                }
                if (window.backend == BackendKind::D3D12)
                {
                    const auto repeated = swapchain.CancelAcquired(std::move(image));
                    if (!std::holds_alternative<ReleasedImage>(*cancelled) ||
                        !IsUsageError(std::get_if<RhiError>(&repeated)))
                    {
                        std::cerr << "DXGI did not release the acquired image exactly once.\n";
                        return ExitCode::Failure;
                    }
                    releasedIndex = image.GetImageIndex();
                    continue;
                }
                auto* returned = std::get_if<ReturnedImage>(&*cancelled);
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
                    !IsUsageError(std::get_if<RhiError>(&repeated)))
                {
                    std::cerr << "Cleanup changed the reservation or allowed a second return.\n";
                    return ExitCode::Failure;
                }

                const auto presented = swapchain.Present(std::move(returned->image));
                if (const auto* failed = std::get_if<PresentNotEnqueued>(&presented))
                {
                    return PrintWindowError(failed->error);
                }
                if (const auto* error = std::get_if<RhiError>(&presented))
                {
                    return PrintWindowError(*error);
                }
                PrintReturned(record, std::get<PresentStatus>(presented));
                if (const auto error = WaitForPoint(queue, returned->point))
                {
                    return PrintWindowError(*error);
                }
                lastValue = record.timelineValue;
            }

            if (releasedIndex)
            {
                auto reacquired = swapchain.Acquire(0);
                auto* again = std::get_if<AcquiredImage>(&reacquired);
                if (!again)
                {
                    std::cerr << "DXGI did not immediately reacquire the cancelled image.\n";
                    return ExitCode::Failure;
                }
                const auto returned = swapchain.CancelAcquired(std::move(*again));
                if (again->GetImageIndex() != *releasedIndex ||
                    !std::holds_alternative<ReleasedImage>(returned))
                {
                    std::cerr << "DXGI did not reacquire and release the same back buffer.\n";
                    return ExitCode::Failure;
                }
                std::cout << "DXGI cancellation: same back buffer reacquired without Present\n";
            }

            if (test.after == WindowAfterCancel::Rebuild)
            {
                const auto rebuilt = swapchain.Rebuild(kClientExtent);
                if (const auto* error = std::get_if<RhiError>(&rebuilt))
                {
                    return PrintWindowError(*error);
                }
                if (std::get<RebuildStatus>(rebuilt) != RebuildStatus::Rebuilt)
                {
                    std::cerr << "Window cancellation test could not rebuild the swapchain.\n";
                    return ExitCode::Failure;
                }
                PrintSwapchain(swapchain.GetInfo());
            }
            std::cout << "Window cancellation test passed: " << (releasedIndex ? 0 : count)
                      << " cleanup submissions" << std::endl;
            return ExitCode::Success;
        }
    }

    ExitCode RunWindowCancelTest(WindowContext& window, WindowCancelTest test)
    {
        const auto status = RunCancellation(window, test);
        if (status != ExitCode::Success || test.after == WindowAfterCancel::Close)
        {
            return status;
        }
        return RunClearSequence(window, window.backend == BackendKind::D3D12 ? 1 : 0)
                   ? ExitCode::Success
                   : ExitCode::Failure;
    }
}
