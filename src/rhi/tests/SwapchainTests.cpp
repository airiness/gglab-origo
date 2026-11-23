#include <origo/core/DevAssert.h>
#include <origo/rhi/AdapterSelection.h>
#include <origo/rhi/Instance.h>
#include <origo/rhi/Surface.h>
#include <origo/rhi/Swapchain.h>

#include "VulkanWaitFaults.h"

#if ORIGO_DEVELOPMENT_BUILD
#include "VulkanDeviceTestAccess.h"
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace
{
    namespace rhi = origo::rhi;
    using rhi::tests::ArmVulkanWaitFault;
    using rhi::tests::VulkanWaitFault;

    enum class ExitCode
    {
        Success = 0,
        Failure = 1,
        InvalidArguments = 2,
        NoAdapter = 77
    };

    enum class WindowCancelPoint
    {
        Acquired,
        Recorded
    };

    enum class WindowAfterCancel
    {
        Continue,
        Rebuild,
        Close
    };

    struct WindowCancelTest
    {
        WindowCancelPoint point;
        WindowAfterCancel after;
    };

    enum class FaultScenario
    {
        SubmitNotEnqueued,
        CleanupNotEnqueued,
        CleanupExhausted,
        PresentNotEnqueued,
        CleanupPresentNotEnqueued,
        WaitTimeout,
        WaitExhausted,
        DeviceLost,
        ExecutionUnknown,
        ShutdownWaitTimeout,
        ShutdownDeviceLost,
        RebuildCollectError,
        RebuildDeviceLost
    };

    // Objects from another instance or an earlier enumeration are rejected before the frames.
    struct ForeignObjectTest
    {
    };

    using Scenario = std::variant<WindowCancelTest, rhi::PresentMode, FaultScenario,
                                  ForeignObjectTest, VulkanWaitFault>;
    using ClearColor = std::array<float, 4>;
    constexpr ClearColor kRed{1.0f, 0.0f, 0.0f, 1.0f};
    constexpr ClearColor kCyan{0.0f, 1.0f, 1.0f, 1.0f};
    constexpr rhi::AccessScope kAcquireOrder{rhi::PipelineStage::ColorAttachmentOutput,
                                             rhi::Access::None};
    constexpr rhi::AccessScope kColorWrite{rhi::PipelineStage::ColorAttachmentOutput,
                                           rhi::Access::ColorAttachmentWrite};
    constexpr uint64_t kAcquireTimeoutNs = 50'000'000;
    constexpr uint64_t kFrameWaitNs = 5'000'000'000;
    constexpr rhi::Extent2D kClientExtent{640, 360};

    struct WindowContext
    {
        rhi::Queue& queue;
        rhi::Swapchain& swapchain;
        rhi::BackendKind backend;
    };

    struct ImageRecord
    {
        uint64_t acquisition;
        uint64_t generation;
        uint32_t index;
        uint64_t timelineValue;
    };

    const char* GetFormatName(rhi::TextureFormat format)
    {
        switch (format)
        {
        case rhi::TextureFormat::Rgba8Unorm:
            return "RGBA8_UNORM";
        case rhi::TextureFormat::Rgba8Srgb:
            return "RGBA8_SRGB";
        case rhi::TextureFormat::Bgra8Unorm:
            return "BGRA8_UNORM";
        case rhi::TextureFormat::Bgra8Srgb:
            return "BGRA8_SRGB";
        }
        return "unknown format";
    }

    const char* GetPresentStatusName(rhi::PresentStatus status)
    {
        switch (status)
        {
        case rhi::PresentStatus::Presented:
            return "accepted";
        case rhi::PresentStatus::Suboptimal:
            return "suboptimal";
        case rhi::PresentStatus::OutOfDate:
            return "out of date";
        }
        return "unknown";
    }
    ExitCode PrintWindowError(const rhi::RhiError& error)
    {
        std::cerr << error.operation << ": " << error.message;
        if (error.backendCode)
        {
            std::cerr << " (" << error.backendCode->text << ')';
        }
        std::cerr << '\n';
        return ExitCode::Failure;
    }

    void PrintSwapchain(const rhi::SwapchainInfo& info)
    {
        std::cout << "Swapchain generation " << info.generation << ": " << info.extent.width << 'x'
                  << info.extent.height << ", " << GetFormatName(info.format) << ", "
                  << info.imageCount << " images, "
                  << (info.presentMode == rhi::PresentMode::Mailbox ? "MAILBOX" : "FIFO")
                  << std::endl;
    }

    void PrintAcquired(const rhi::AcquiredImage& image)
    {
        std::cout << "Acquired window image: acquisition " << image.GetAcquisitionId()
                  << ", generation " << image.GetGeneration() << ", image " << image.GetImageIndex()
                  << std::endl;
    }

    ImageRecord DescribeImage(const rhi::PresentableImage& image, rhi::SyncPoint point)
    {
        return {image.GetAcquisitionId(), image.GetGeneration(), image.GetImageIndex(),
                point.GetValue()};
    }

    void PrintPresented(const char* color, const ImageRecord& image)
    {
        std::cout << "Presented " << color << ": image " << image.index << ", graphics timeline "
                  << image.timelineValue << ", generation " << image.generation << ", acquisition "
                  << image.acquisition << std::endl;
    }

    void PrintReturned(const ImageRecord& image, rhi::PresentStatus status)
    {
        std::cout << "cleanup: acquisition " << image.acquisition << ", generation "
                  << image.generation << ", image " << image.index << ", graphics timeline "
                  << image.timelineValue << ", present " << GetPresentStatusName(status)
                  << std::endl;
    }

    bool IsUsageError(const rhi::RhiError* error)
    {
        return error && error->kind == rhi::RhiErrorKind::InvalidUsage;
    }

    std::optional<rhi::RhiError> BeginColorTarget(rhi::CommandList& list,
                                                  const rhi::Texture& texture)
    {
        using rhi::ImageLayout;
        return list.Barrier(texture, {ImageLayout::Undefined, ImageLayout::ColorAttachment,
                                      kAcquireOrder, kColorWrite});
    }

    // Clears a color-attachment image and leaves it ready to present.
    std::optional<rhi::RhiError> FinishClear(rhi::CommandList& list, const rhi::Texture& texture,
                                             const ClearColor& color)
    {
        if (auto error = list.BeginRendering(texture, color))
        {
            return error;
        }
        if (auto error = list.EndRendering())
        {
            return error;
        }
        using rhi::ImageLayout;
        return list.Barrier(texture,
                            {ImageLayout::ColorAttachment, ImageLayout::Present, kColorWrite, {}});
    }

    std::variant<rhi::CommandList, rhi::RhiError>
    RecordFrame(rhi::Queue& queue, rhi::AcquiredImage& image, const ClearColor& color)
    {
        auto begun = queue.Begin();
        if (auto* error = std::get_if<rhi::RhiError>(&begun))
        {
            return std::move(*error);
        }
        auto& list = std::get<rhi::CommandList>(begun);
        const auto& texture = image.GetTexture();
        if (auto error = BeginColorTarget(list, texture))
        {
            return std::move(*error);
        }
        if (auto error = FinishClear(list, texture, color))
        {
            return std::move(*error);
        }
        return std::move(list);
    }

    using CancelResult =
        std::variant<rhi::ReturnedImage, rhi::ReleasedImage, rhi::CancelNotEnqueued, rhi::RhiError>;

    constexpr unsigned kAcquireAttempts = 20;

    static_assert(
        !std::is_constructible_v<
            rhi::Texture, decltype(std::move(std::declval<rhi::AcquiredImage&>().GetTexture()))>);

    // Retries an acquire that found no image in time.
    std::variant<rhi::AcquiredImage, rhi::RhiError> AcquireImage(rhi::Swapchain& swapchain,
                                                                 const char* test)
    {
        for (unsigned attempt = 0; attempt < kAcquireAttempts; ++attempt)
        {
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
            return rhi::RhiError{"wait for graphics", "the submitted point did not complete", {}};
        }
        return {};
    }

    // A rejected submission leaves the list and image with the caller, so the list that was
    // rejected empty and then unfinished is completed and used.
    std::variant<rhi::CommandList, rhi::RhiError>
    RecordAfterIncompleteSubmissions(rhi::Queue& queue, rhi::AcquiredImage& image)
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

        const auto& texture = image.GetTexture();
        if (auto error = BeginColorTarget(list, texture))
        {
            return std::move(*error);
        }
        const auto unfinished = queue.Submit(std::move(list), std::move(image));
        if (!IsUsageError(std::get_if<rhi::RhiError>(&unfinished)))
        {
            return rhi::RhiError{
                "window cancellation test", "a list without a Present layout was submitted", {}};
        }
        if (auto error = FinishClear(list, texture, kRed))
        {
            return std::move(*error);
        }
        std::cout << "Incomplete submissions rejected; completing the same list and image"
                  << std::endl;
        return std::move(list);
    }

    ExitCode RunWindowCancelTest(WindowContext& window, WindowCancelTest test)
    {
        auto& queue = window.queue;
        auto& swapchain = window.swapchain;
        // Run past the image and frame-slot counts so command storage and acquire
        // objects are reused.
        const auto count =
            test.after == WindowAfterCancel::Continue ? 2 * swapchain.GetInfo().imageCount + 2 : 1u;
        uint64_t lastValue = 0;
        std::optional<uint32_t> releasedIndex;
        for (uint32_t iteration = 0; iteration < count; ++iteration)
        {
            auto acquired = AcquireImage(swapchain, "window cancellation test");
            if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
            {
                return PrintWindowError(*error);
            }
            auto& image = std::get<rhi::AcquiredImage>(acquired);
            if (releasedIndex && *releasedIndex != image.GetImageIndex())
            {
                std::cerr << "DXGI advanced the back buffer after cancellation.\n";
                return ExitCode::Failure;
            }
            const auto second = swapchain.Acquire(0);
            const auto rebuilt = swapchain.Rebuild(kClientExtent);
            if (!IsUsageError(std::get_if<rhi::RhiError>(&second)) ||
                !IsUsageError(std::get_if<rhi::RhiError>(&rebuilt)))
            {
                std::cerr << "Outstanding image did not block acquire and rebuild.\n";
                return ExitCode::Failure;
            }

            std::optional<CancelResult> cancelled;
            if (test.point == WindowCancelPoint::Recorded)
            {
                auto recorded = iteration == 0 ? RecordAfterIncompleteSubmissions(queue, image)
                                               : RecordFrame(queue, image, kRed);
                if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
                {
                    return PrintWindowError(*error);
                }
                if (window.backend == rhi::BackendKind::D3D12)
                {
                    const auto missingList = swapchain.CancelAcquired(std::move(image));
                    if (!IsUsageError(std::get_if<rhi::RhiError>(&missingList)))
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
            if (window.backend == rhi::BackendKind::D3D12)
            {
                const auto repeated = swapchain.CancelAcquired(std::move(image));
                if (!std::holds_alternative<rhi::ReleasedImage>(*cancelled) ||
                    !IsUsageError(std::get_if<rhi::RhiError>(&repeated)))
                {
                    std::cerr << "DXGI did not release the acquired image exactly once.\n";
                    return ExitCode::Failure;
                }
                releasedIndex = image.GetImageIndex();
                continue;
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

        if (releasedIndex)
        {
            auto reacquired = swapchain.Acquire(0);
            auto* again = std::get_if<rhi::AcquiredImage>(&reacquired);
            if (!again)
            {
                std::cerr << "DXGI did not immediately reacquire the cancelled image.\n";
                return ExitCode::Failure;
            }
            const auto returned = swapchain.CancelAcquired(std::move(*again));
            if (again->GetImageIndex() != *releasedIndex ||
                !std::holds_alternative<rhi::ReleasedImage>(returned))
            {
                std::cerr << "DXGI did not reacquire and release the same back buffer.\n";
                return ExitCode::Failure;
            }
            std::cout << "DXGI cancellation: same back buffer reacquired without Present\n";
        }

        if (test.after == WindowAfterCancel::Rebuild)
        {
            const auto rebuilt = swapchain.Rebuild(kClientExtent);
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
        std::cout << "Window cancellation test passed: " << (releasedIndex ? 0 : count)
                  << " cleanup submissions" << std::endl;
        return ExitCode::Success;
    }

    using SubmitResult = std::variant<rhi::SubmittedImage, rhi::ImageNotEnqueued, rhi::RhiError>;
    using PresentResult = std::variant<rhi::PresentStatus, rhi::PresentNotEnqueued, rhi::RhiError>;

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

    std::optional<rhi::PresentStatus> TakePresented(const PresentResult& result)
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

#if ORIGO_DEVELOPMENT_BUILD
    constexpr unsigned kFaultAttempts = 2;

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
        auto retried = swapchain.CancelAcquired(std::move(failed->image), std::move(failed->list));
        if (const auto* again = std::get_if<rhi::CancelNotEnqueued>(&retried))
        {
            PrintWindowError(again->error);
            std::cout << "Fault test gave up returning the image after " << kFaultAttempts
                      << " attempts" << std::endl;
            return {};
        }
        return TakeReturned(std::move(retried));
    }

    // A definite not-enqueued present keeps the image's point, so only the present repeats.
    std::optional<rhi::PresentStatus> PresentForFaultTest(rhi::Swapchain& swapchain,
                                                          rhi::PresentableImage&& image)
    {
        auto presented = swapchain.Present(std::move(image));
        auto* failed = std::get_if<rhi::PresentNotEnqueued>(&presented);
        if (!failed)
        {
            return TakePresented(presented);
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

    void ReportDeviceFault(rhi::Queue& queue, rhi::Swapchain& swapchain, rhi::RhiErrorKind kind)
    {
        const auto acquired = swapchain.Acquire(0);
        const auto begun = queue.Begin();
        const auto latched = [kind](const rhi::RhiError* error)
        { return error && error->kind == kind; };
        if (latched(std::get_if<rhi::RhiError>(&acquired)) &&
            latched(std::get_if<rhi::RhiError>(&begun)))
        {
            std::cout << "Fault test stopped: the device fault blocks further acquire and "
                         "begin"
                      << std::endl;
        }
    }

    // The first frame warms up; the device's fault plan targets the second.
    ExitCode RunWindowFaultTest(WindowContext& window, FaultScenario test)
    {
        using Test = FaultScenario;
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
            auto submitted = cleanup
                                 ? ReturnForFaultTest(swapchain, std::move(list), std::move(image))
                                 : SubmitForFaultTest(queue, std::move(list), std::move(image));
            if (!submitted)
            {
                if (target && test == Test::DeviceLost)
                {
                    ReportDeviceFault(queue, swapchain, rhi::RhiErrorKind::DeviceLost);
                }
                if (target && test == Test::ExecutionUnknown)
                {
                    ReportDeviceFault(queue, swapchain, rhi::RhiErrorKind::ExecutionUnknown);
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

    // Each case replaces calls by operation and per-operation call number, so it does not
    // depend on timeline values. The window fault tests present one frame before the
    // target.
    rhi::vulkan::FaultPlan MakeFaultPlan(FaultScenario test)
    {
        using rhi::vulkan::FaultOperation;
        using rhi::vulkan::FaultPlan;
        constexpr auto kNotEnqueued = VK_ERROR_OUT_OF_HOST_MEMORY;
        switch (test)
        {
        case FaultScenario::SubmitNotEnqueued:
        case FaultScenario::CleanupNotEnqueued:
            return FaultPlan{{FaultOperation::Submit, 2, kNotEnqueued}};
        case FaultScenario::CleanupExhausted:
            return FaultPlan{{FaultOperation::Submit, 2, kNotEnqueued, true}};
        case FaultScenario::PresentNotEnqueued:
        case FaultScenario::CleanupPresentNotEnqueued:
            return FaultPlan{{FaultOperation::Present, 2, kNotEnqueued}};
        case FaultScenario::WaitTimeout:
            return FaultPlan{{FaultOperation::TimelineWait, 2, VK_TIMEOUT}};
        case FaultScenario::WaitExhausted:
            return FaultPlan{{FaultOperation::TimelineWait, 2, VK_TIMEOUT, true},
                             {FaultOperation::ShutdownTimelineWait, 1, VK_TIMEOUT}};
        case FaultScenario::DeviceLost:
            return FaultPlan{{FaultOperation::Submit, 2, VK_ERROR_DEVICE_LOST}};
        case FaultScenario::ExecutionUnknown:
            // Neither a definite not-enqueued result nor device loss.
            return FaultPlan{{FaultOperation::Submit, 2, VK_ERROR_UNKNOWN}};
        case FaultScenario::ShutdownWaitTimeout:
            return FaultPlan{{FaultOperation::ShutdownTimelineWait, 1, VK_TIMEOUT}};
        case FaultScenario::ShutdownDeviceLost:
            return FaultPlan{{FaultOperation::ShutdownIdleWait, 1, VK_ERROR_DEVICE_LOST}};
        case FaultScenario::RebuildCollectError:
            return FaultPlan{{FaultOperation::RebuildCollect, 1, VK_ERROR_OUT_OF_HOST_MEMORY}};
        case FaultScenario::RebuildDeviceLost:
            return FaultPlan{{FaultOperation::RebuildCollect, 1, VK_ERROR_DEVICE_LOST}};
        }
        return {};
    }
#endif

    bool PresentClear(WindowContext& window, bool cyan, bool wait, uint64_t expectedPoint = 0)
    {
        auto acquired = AcquireImage(window.swapchain, "present test frame");
        if (const auto* error = std::get_if<rhi::RhiError>(&acquired))
        {
            PrintWindowError(*error);
            return false;
        }
        auto& image = std::get<rhi::AcquiredImage>(acquired);
        auto recorded = RecordFrame(window.queue, image, cyan ? kCyan : kRed);
        if (const auto* error = std::get_if<rhi::RhiError>(&recorded))
        {
            PrintWindowError(*error);
            return false;
        }
        auto submitted = TakeSubmitted(
            window.queue.Submit(std::get<rhi::CommandList>(std::move(recorded)), std::move(image)));
        if (!submitted)
        {
            return false;
        }
        auto& [point, presentable] = *submitted;
        const auto record = DescribeImage(presentable, point);
        const auto status = TakePresented(window.swapchain.Present(std::move(presentable)));
        if (!status)
        {
            return false;
        }
        if (*status == rhi::PresentStatus::OutOfDate)
        {
            std::cerr << "Test frame went out of date before its present was queued.\n";
            return false;
        }
        PrintPresented(cyan ? "cyan" : "red", record);
        if (expectedPoint && point.GetValue() != expectedPoint)
        {
            std::cerr << "The graphics timeline changed before its first present.\n";
            return false;
        }
        if (wait)
        {
            if (const auto error = WaitForPoint(window.queue, point))
            {
                PrintWindowError(*error);
                return false;
            }
        }
        return true;
    }

    bool RunClearSequence(WindowContext& window, uint64_t expectedFirstPoint = 0)
    {
        if (!PresentClear(window, false, true, expectedFirstPoint))
        {
            return false;
        }
        // Present past the image count so reacquiring a presented image can retire old generations.
        const auto count = window.swapchain.GetInfo().imageCount + 1;
        for (uint32_t i = 0; i < count; ++i)
        {
            if (!PresentClear(window, true, true))
            {
                return false;
            }
        }
        return true;
    }

    // Generations 1 and 2 each queue one present before rebuilding to generation 3.
    bool RunRebuildChainTest(WindowContext& window)
    {
        const bool dxgi = window.backend == rhi::BackendKind::D3D12;
        for (uint32_t generation = 1; generation <= 2; ++generation)
        {
            if (!PresentClear(window, false, true, dxgi ? generation : 0))
            {
                return false;
            }
            const auto extent = dxgi ? rhi::Extent2D{kClientExtent.width + 32 * generation,
                                                     kClientExtent.height + 16 * generation}
                                     : kClientExtent;
            const auto result = window.swapchain.Rebuild(extent);
            if (const auto* error = std::get_if<rhi::RhiError>(&result))
            {
                PrintWindowError(*error);
                return false;
            }
            if (std::get<rhi::RebuildStatus>(result) != rhi::RebuildStatus::Rebuilt)
            {
                std::cerr << "Rebuild chain test could not rebuild the swapchain.\n";
                return false;
            }
            const auto info = window.swapchain.GetInfo();
            if (dxgi && (info.extent != extent || info.generation != generation + 1))
            {
                std::cerr << "DXGI resize did not publish the requested generation and extent.\n";
                return false;
            }
            PrintSwapchain(info);
        }
        std::cout << "Rebuild chain test: generations 1 and 2 presented once before "
                     "rebuilding to generation 3"
                  << std::endl;
        return RunClearSequence(window, dxgi ? 3 : 0);
    }

    // Generation 1 queues one present before the rebuild to generation 2.
    ExitCode RunRebuildFaultTest(WindowContext& window, bool lost, bool nativeWait = false)
    {
        if (!PresentClear(window, false, true))
        {
            return ExitCode::Failure;
        }
        if (nativeWait)
        {
            ArmVulkanWaitFault(VulkanWaitFault::RetiredPresentFence);
        }
        const auto rebuilt = window.swapchain.Rebuild(kClientExtent);
        const auto* error = std::get_if<rhi::RhiError>(&rebuilt);
        if (!error)
        {
            std::cerr << "The rebuild did not report its failed collection.\n";
            return ExitCode::Failure;
        }
        PrintWindowError(*error);
        const auto kind = lost ? rhi::RhiErrorKind::DeviceLost : rhi::RhiErrorKind::Backend;
        if (error->kind != kind || window.swapchain.GetInfo().generation != 2)
        {
            std::cerr << "The failed collection did not keep the new generation current.\n";
            return ExitCode::Failure;
        }
        PrintSwapchain(window.swapchain.GetInfo());
#if ORIGO_DEVELOPMENT_BUILD
        if (lost)
        {
            ReportDeviceFault(window.queue, window.swapchain, kind);
            return ExitCode::Failure;
        }
#endif
        if (!RunClearSequence(window))
        {
            return ExitCode::Failure;
        }
        std::cout << "Rebuild collection test: generation 2 stayed usable after the failed "
                     "collection"
                  << std::endl;
        return ExitCode::Success;
    }

    ExitCode RunShutdownFrames(WindowContext& window)
    {
        // Leave the final submission unconfirmed so shutdown must establish its completion.
        return PresentClear(window, false, true) && PresentClear(window, true, false)
                   ? ExitCode::Success
                   : ExitCode::Failure;
    }

    ExitCode RunScenario(WindowContext& window, const Scenario& scenario)
    {
        if (const auto* cancel = std::get_if<WindowCancelTest>(&scenario))
        {
            const auto status = RunWindowCancelTest(window, *cancel);
            if (status != ExitCode::Success || cancel->after == WindowAfterCancel::Close)
            {
                return status;
            }
            return RunClearSequence(window, window.backend == rhi::BackendKind::D3D12 ? 1 : 0)
                       ? ExitCode::Success
                       : ExitCode::Failure;
        }
        if (std::holds_alternative<rhi::PresentMode>(scenario))
        {
            return RunRebuildChainTest(window) ? ExitCode::Success : ExitCode::Failure;
        }
        if (std::holds_alternative<ForeignObjectTest>(scenario))
        {
            return RunClearSequence(window) ? ExitCode::Success : ExitCode::Failure;
        }
        if (const auto* fault = std::get_if<VulkanWaitFault>(&scenario))
        {
            return *fault == VulkanWaitFault::RetiredPresentFence
                       ? RunRebuildFaultTest(window, false, true)
                       : RunShutdownFrames(window);
        }
#if ORIGO_DEVELOPMENT_BUILD
        const auto fault = std::get<FaultScenario>(scenario);
        if (fault == FaultScenario::ShutdownWaitTimeout ||
            fault == FaultScenario::ShutdownDeviceLost)
        {
            return RunShutdownFrames(window);
        }
        if (fault == FaultScenario::RebuildCollectError ||
            fault == FaultScenario::RebuildDeviceLost)
        {
            return RunRebuildFaultTest(window, fault == FaultScenario::RebuildDeviceLost);
        }
        return RunWindowFaultTest(window, fault);
#else
        return ExitCode::InvalidArguments;
#endif
    }

    struct NamedScenario
    {
        std::string_view name;
        Scenario scenario;
    };

    // The runner reads this list through --list-cases, so a configuration only offers the
    // cases it can run.
    constexpr NamedScenario kScenarios[] = {
        {"cancel-acquire-continue",
         WindowCancelTest{WindowCancelPoint::Acquired, WindowAfterCancel::Continue}},
        {"cancel-acquire-rebuild",
         WindowCancelTest{WindowCancelPoint::Acquired, WindowAfterCancel::Rebuild}},
        {"cancel-acquire-close",
         WindowCancelTest{WindowCancelPoint::Acquired, WindowAfterCancel::Close}},
        {"cancel-record-continue",
         WindowCancelTest{WindowCancelPoint::Recorded, WindowAfterCancel::Continue}},
        {"cancel-record-rebuild",
         WindowCancelTest{WindowCancelPoint::Recorded, WindowAfterCancel::Rebuild}},
        {"cancel-record-close",
         WindowCancelTest{WindowCancelPoint::Recorded, WindowAfterCancel::Close}},
        {"rebuild-chain-fifo", rhi::PresentMode::Fifo},
        {"rebuild-chain-mailbox", rhi::PresentMode::Mailbox},
        {"foreign-objects", ForeignObjectTest{}},
        {"native-rebuild-collect-error", VulkanWaitFault::RetiredPresentFence},
        {"native-shutdown-device-lost", VulkanWaitFault::ShutdownDeviceIdle},
#if ORIGO_DEVELOPMENT_BUILD
        {"submit-not-enqueued", FaultScenario::SubmitNotEnqueued},
        {"cleanup-not-enqueued", FaultScenario::CleanupNotEnqueued},
        {"cleanup-exhausted", FaultScenario::CleanupExhausted},
        {"present-not-enqueued", FaultScenario::PresentNotEnqueued},
        {"cleanup-present-not-enqueued", FaultScenario::CleanupPresentNotEnqueued},
        {"wait-timeout", FaultScenario::WaitTimeout},
        {"wait-exhausted", FaultScenario::WaitExhausted},
        {"device-lost", FaultScenario::DeviceLost},
        {"execution-unknown", FaultScenario::ExecutionUnknown},
        {"shutdown-wait-timeout", FaultScenario::ShutdownWaitTimeout},
        {"shutdown-device-lost", FaultScenario::ShutdownDeviceLost},
        {"rebuild-collect-error", FaultScenario::RebuildCollectError},
        {"rebuild-device-lost", FaultScenario::RebuildDeviceLost},
#endif
    };

    std::optional<Scenario> ParseScenario(std::string_view name)
    {
        const auto found = std::ranges::find(kScenarios, name, &NamedScenario::name);
        if (found == std::ranges::end(kScenarios))
        {
            return {};
        }
        return found->scenario;
    }

    // A second instance's surface and adapter, and an adapter from an earlier enumeration of
    // this instance, are all usage errors.
    bool CheckForeignObjects(rhi::Instance& instance, rhi::Surface& surface, rhi::Device& device,
                             const rhi::AdapterId& adapter, rhi::Win32WindowHandle window)
    {
        auto createdInstance =
            rhi::Instance::Create({.backend = instance.GetBackendKind(), .presentation = true});
        if (const auto* error = std::get_if<rhi::RhiError>(&createdInstance))
        {
            PrintWindowError(*error);
            return false;
        }
        auto& other = std::get<rhi::Instance>(createdInstance);
        auto createdSurface = rhi::Surface::Create(other, window);
        if (const auto* error = std::get_if<rhi::RhiError>(&createdSurface))
        {
            PrintWindowError(*error);
            return false;
        }
        auto& foreign = std::get<rhi::Surface>(createdSurface);
        const auto enumerated = other.EnumerateAdapters({.surface = &foreign});
        if (const auto* error = std::get_if<rhi::RhiError>(&enumerated))
        {
            PrintWindowError(*error);
            return false;
        }
        const auto& candidates = std::get<std::vector<rhi::AdapterCandidate>>(enumerated);
        if (candidates.empty())
        {
            std::cerr << "The second instance enumerated no adapter.\n";
            return false;
        }

        const auto rejected = [](const char* check, const auto& result)
        {
            if (IsUsageError(std::get_if<rhi::RhiError>(&result)))
            {
                return true;
            }
            std::cerr << "Foreign object test: " << check << " was not a usage error.\n";
            return false;
        };
        auto& queue = device.GetGraphicsQueue();
        if (!rejected("enumeration with a foreign surface",
                      instance.EnumerateAdapters({.surface = &foreign})) ||
            !rejected("a device on a foreign surface",
                      instance.CreateDevice(adapter, {.presentation = &foreign})) ||
            !rejected("a swapchain on a foreign surface",
                      rhi::Swapchain::Create(device, queue, foreign,
                                             {kClientExtent, rhi::PresentMode::Fifo})) ||
            !rejected("an adapter from another instance",
                      instance.CreateDevice(candidates.front().id, {.presentation = &surface})))
        {
            return false;
        }
        // A new enumeration makes the device's adapter identifier stale.
        const auto again = instance.EnumerateAdapters({.surface = &surface});
        if (const auto* error = std::get_if<rhi::RhiError>(&again))
        {
            PrintWindowError(*error);
            return false;
        }
        if (!rejected("an adapter from an earlier enumeration",
                      instance.CreateDevice(adapter, {.presentation = &surface})))
        {
            return false;
        }
        std::cout << "Foreign object test: foreign surface, foreign adapter and stale adapter "
                     "rejected"
                  << std::endl;
        return true;
    }

    void PrintAdapter(const rhi::Instance& instance, const rhi::AdapterInfo& adapter)
    {
        std::cout << "Selected adapter: " << adapter.name << " ("
                  << (adapter.deviceUuid   ? rhi::FormatAdapterUuid(*adapter.deviceUuid)
                      : adapter.deviceLuid ? rhi::FormatAdapterRequest(*adapter.deviceLuid)
                                           : "no UUID or LUID")
                  << ")\nBuild configuration: " << ORIGO_BUILD_CONFIGURATION;
        if (adapter.driver)
        {
            std::cout << "\nDriver: " << adapter.driver->name << " (" << adapter.driver->info
                      << ')';
        }
        for (const auto& detail : adapter.backendDetails)
        {
            std::cout << '\n' << detail.label << ": " << detail.value;
        }
        // The runner records the loaded runtime, such as the D3D12 Agility SDK.
        for (const auto& detail : instance.GetBackendDetails())
        {
            std::cout << '\n' << detail.label << ": " << detail.value;
        }
        std::cout << std::endl;
    }

    ExitCode RunSwapchain(rhi::Device& device, rhi::Surface& surface, const Scenario& scenario,
                          rhi::BackendKind backend)
    {
        const auto* nativeFault = std::get_if<VulkanWaitFault>(&scenario);
        if (nativeFault && *nativeFault == VulkanWaitFault::RetiredPresentFence)
        {
            const auto& details = device.GetAdapterInfo().backendDetails;
            const auto retirement =
                std::ranges::find(details, "swapchainRetirement", &rhi::BackendDetail::key);
            if (retirement == details.end() || !retirement->value.ends_with(" present fences"))
            {
                std::cout << "Native rebuild collection requires present fences.\n";
                return ExitCode::NoAdapter;
            }
        }
#if ORIGO_DEVELOPMENT_BUILD
        if (const auto* fault = std::get_if<FaultScenario>(&scenario))
        {
            rhi::DeviceAccess::SetFaultPlan(device, MakeFaultPlan(*fault));
        }
#endif
        auto& queue = device.GetGraphicsQueue();
        const auto* mode = std::get_if<rhi::PresentMode>(&scenario);
        auto created = rhi::Swapchain::Create(
            device, queue, surface, {kClientExtent, mode ? *mode : rhi::PresentMode::Fifo});
        if (backend == rhi::BackendKind::D3D12 && mode && *mode == rhi::PresentMode::Mailbox)
        {
            if (!IsUsageError(std::get_if<rhi::RhiError>(&created)))
            {
                std::cerr << "DXGI did not reject MAILBOX as unsupported.\n";
                return ExitCode::Failure;
            }
            std::cout << "DXGI rejected MAILBOX\n";
            return ExitCode::Success;
        }
        if (const auto* error = std::get_if<rhi::RhiError>(&created))
        {
            return PrintWindowError(*error);
        }
        auto& swapchain = std::get<rhi::Swapchain>(created);
        PrintSwapchain(swapchain.GetInfo());
        WindowContext context{queue, swapchain, backend};
        const auto status = RunScenario(context, scenario);
        if (status == ExitCode::Success && nativeFault &&
            *nativeFault == VulkanWaitFault::ShutdownDeviceIdle)
        {
            ArmVulkanWaitFault(*nativeFault);
        }
        if (const auto error = std::move(swapchain).Shutdown())
        {
            return PrintWindowError(*error);
        }
        return status;
    }

    struct HiddenWindow
    {
        HWND handle;
        ~HiddenWindow() { DestroyWindow(handle); }
    };

    ExitCode Run(const Scenario& scenario, const std::optional<rhi::AdapterRequest>& requested,
                 rhi::BackendKind backend)
    {
        const HINSTANCE module = GetModuleHandleW(nullptr);
        const auto handle = CreateWindowExW(0, L"STATIC", L"Origo RHI swapchain test", WS_POPUP, 0,
                                            0, kClientExtent.width, kClientExtent.height, nullptr,
                                            nullptr, module, nullptr);
        if (!handle)
        {
            std::cerr << "CreateWindowExW: Win32 error " << GetLastError() << '\n';
            return ExitCode::Failure;
        }
        const HiddenWindow window{handle};
        auto created = rhi::Instance::Create({.backend = backend, .presentation = true});
        if (const auto* error = std::get_if<rhi::RhiError>(&created))
        {
            return PrintWindowError(*error);
        }
        auto& instance = std::get<rhi::Instance>(created);
        auto target = rhi::Surface::Create(instance, {window.handle, module});
        if (const auto* error = std::get_if<rhi::RhiError>(&target))
        {
            return PrintWindowError(*error);
        }
        auto& surface = std::get<rhi::Surface>(target);
        auto enumerated = instance.EnumerateAdapters({.surface = &surface});
        if (const auto* error = std::get_if<rhi::RhiError>(&enumerated))
        {
            return PrintWindowError(*error);
        }
        auto selection = rhi::SelectAdapters(
            std::get<std::vector<rhi::AdapterCandidate>>(std::move(enumerated)), requested);
        if (selection.attempts.empty() && !requested)
        {
            std::cerr << "No eligible presentation adapter.\n";
            return ExitCode::NoAdapter;
        }
        rhi::AdapterId adapter;
        auto result = rhi::CreateOnSelectedAdapter<rhi::Device>(
            selection, "window test device",
            [&](const rhi::AdapterId& id)
            {
                adapter = id;
                return instance.CreateDevice(id, {.presentation = &surface});
            });
        if (const auto* error = std::get_if<rhi::RhiError>(&result))
        {
            return PrintWindowError(*error);
        }
        auto& device = std::get<rhi::Device>(result);
        PrintAdapter(instance, device.GetAdapterInfo());
        const bool foreignRejected =
            !std::holds_alternative<ForeignObjectTest>(scenario) ||
            CheckForeignObjects(instance, surface, device, adapter, {window.handle, module});
        const auto status =
            foreignRejected ? RunSwapchain(device, surface, scenario, backend) : ExitCode::Failure;
        if (const auto error = std::move(device).Shutdown())
        {
            return PrintWindowError(*error);
        }
        return status;
    }
}

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--list-cases")
    {
        for (const auto& [name, scenario] : kScenarios)
        {
            std::cout << name << '\n';
        }
        return static_cast<int>(ExitCode::Success);
    }
    if (argc < 2 || argc % 2)
    {
        std::cerr << "Usage: origo-rhi-swapchain-tests <case> [--adapter <uuid>|luid:<hex>] "
                     "[--backend vulkan|d3d12]\n"
                     "       origo-rhi-swapchain-tests --list-cases\n";
        return static_cast<int>(ExitCode::InvalidArguments);
    }
    const auto scenario = ParseScenario(argv[1]);
    if (!scenario)
    {
        std::cerr << "Unknown case or fault case outside a development build: " << argv[1] << '\n';
        return static_cast<int>(ExitCode::InvalidArguments);
    }
    std::optional<rhi::AdapterRequest> adapter;
    auto backend = rhi::BackendKind::Vulkan;
    bool backendSet = false;
    for (int i = 2; i < argc; i += 2)
    {
        const std::string_view argument = argv[i];
        const std::string_view value = argv[i + 1];
        if (argument == "--adapter" && !adapter && (adapter = rhi::ParseAdapterRequest(value)))
        {
            continue;
        }
        if (argument == "--backend" && !backendSet && (value == "vulkan" || value == "d3d12"))
        {
            backend = value == "d3d12" ? rhi::BackendKind::D3D12 : rhi::BackendKind::Vulkan;
            backendSet = true;
            continue;
        }
        std::cerr << "Invalid option or value: " << argument << ' ' << value << '\n';
        return static_cast<int>(ExitCode::InvalidArguments);
    }
    if (backend == rhi::BackendKind::D3D12 && (std::holds_alternative<FaultScenario>(*scenario) ||
                                               std::holds_alternative<VulkanWaitFault>(*scenario)))
    {
        std::cerr << "The fault scenario requires Vulkan.\n";
        return static_cast<int>(ExitCode::InvalidArguments);
    }
    return static_cast<int>(Run(*scenario, adapter, backend));
}
