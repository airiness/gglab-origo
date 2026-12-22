#include "SwapchainTestSupport.h"

#include <origo/rhi/RhiError.h>

#include <iostream>
#include <utility>

namespace origo::rhi::tests
{
    namespace
    {
        constexpr ClearColor kCyan{0.0f, 1.0f, 1.0f, 1.0f};
        constexpr AccessScope kAcquireOrder{PipelineStage::ColorAttachmentOutput, Access::None};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr uint64_t kAcquireTimeoutNs = 50'000'000;
        constexpr uint64_t kFrameWaitNs = 5'000'000'000;
        constexpr unsigned kAcquireAttempts = 20;
    }

    void PrintAdapter(const Instance& instance, const AdapterInfo& adapter)
    {
        std::cout << "Selected adapter: " << adapter.name << " ("
                  << (adapter.deviceUuid   ? FormatAdapterUuid(*adapter.deviceUuid)
                      : adapter.deviceLuid ? FormatAdapterRequest(*adapter.deviceLuid)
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
        for (const auto& detail : instance.GetBackendDetails())
        {
            std::cout << '\n' << detail.label << ": " << detail.value;
        }
        std::cout << std::endl;
    }

    const char* GetFormatName(TextureFormat format)
    {
        switch (format)
        {
        case TextureFormat::Rgba8Unorm:
            return "RGBA8_UNORM";
        case TextureFormat::Rgba8Srgb:
            return "RGBA8_SRGB";
        case TextureFormat::Bgra8Unorm:
            return "BGRA8_UNORM";
        case TextureFormat::Bgra8Srgb:
            return "BGRA8_SRGB";
        case TextureFormat::D32Float:
            return "D32_FLOAT";
        }
        return "unknown format";
    }

    void PrintAcquired(const AcquiredImage& image)
    {
        std::cout << "Acquired window image: acquisition " << image.GetAcquisitionId()
                  << ", generation " << image.GetGeneration() << ", image " << image.GetImageIndex()
                  << std::endl;
    }

    namespace
    {
        void PrintPresented(const char* color, const ImageRecord& image)
        {
            std::cout << "Presented " << color << ": image " << image.index
                      << ", graphics timeline " << image.timelineValue << ", generation "
                      << image.generation << ", acquisition " << image.acquisition << std::endl;
        }

        using SubmitResult = std::variant<SubmittedImage, ImageNotEnqueued, RhiError>;
        using PresentResult = std::variant<PresentStatus, PresentNotEnqueued, RhiError>;

        std::optional<SubmittedImage> TakeSubmitted(SubmitResult&& result)
        {
            if (auto* submitted = std::get_if<SubmittedImage>(&result))
            {
                return std::move(*submitted);
            }
            if (const auto* failed = std::get_if<ImageNotEnqueued>(&result))
            {
                PrintWindowError(failed->error);
            }
            else
            {
                PrintWindowError(std::get<RhiError>(result));
            }
            return {};
        }

        std::optional<PresentStatus> TakePresented(const PresentResult& result)
        {
            if (const auto* status = std::get_if<PresentStatus>(&result))
            {
                return *status;
            }
            if (const auto* failed = std::get_if<PresentNotEnqueued>(&result))
            {
                PrintWindowError(failed->error);
            }
            else
            {
                PrintWindowError(std::get<RhiError>(result));
            }
            return {};
        }
    }

    ExitCode PrintWindowError(const RhiError& error)
    {
        std::cerr << rhi::FormatError(error) << '\n';
        return ExitCode::Failure;
    }

    const char* GetPresentModeName(PresentMode mode)
    {
        switch (mode)
        {
        case PresentMode::Fifo:
            return "FIFO";
        case PresentMode::Mailbox:
            return "MAILBOX";
        case PresentMode::Immediate:
            return "IMMEDIATE";
        }
        return "UNKNOWN";
    }

    void PrintSwapchain(const SwapchainInfo& info)
    {
        std::cout << "Swapchain generation " << info.generation << ": " << info.extent.width << 'x'
                  << info.extent.height << ", " << GetFormatName(info.format) << ", "
                  << info.imageCount << " images, " << GetPresentModeName(info.presentMode)
                  << std::endl;
    }

    ImageRecord DescribeImage(const PresentableImage& image, SyncPoint point)
    {
        return {image.GetAcquisitionId(), image.GetGeneration(), image.GetImageIndex(),
                point.GetValue()};
    }

    bool IsUsageError(const RhiError* error)
    {
        return error && error->kind == RhiErrorKind::InvalidUsage;
    }

    std::optional<RhiError> BeginColorTarget(CommandList& list, const AcquiredImage& image)
    {
        return list.Barrier(image, {ImageLayout::Undefined, ImageLayout::ColorAttachment,
                                    kAcquireOrder, kColorWrite});
    }

    // Clear and optionally draw over the entire client area before presenting.
    std::optional<RhiError> FinishClear(CommandList& list, const AcquiredImage& image,
                                        const ClearColor& color, const GraphicsPipelineHandle* draw,
                                        Extent2D extent)
    {
        if (auto error = list.BeginRendering(image, color))
        {
            return error;
        }
        if (draw)
        {
            if (auto error = list.Draw(*draw, {},
                                       {.vertexCount = 3,
                                        .viewport = {0, 0, static_cast<float>(extent.width),
                                                     static_cast<float>(extent.height)},
                                        .scissor = {0, 0, extent.width, extent.height}}))
            {
                return error;
            }
        }
        if (auto error = list.EndRendering())
        {
            return error;
        }
        return list.Barrier(image,
                            {ImageLayout::ColorAttachment, ImageLayout::Present, kColorWrite, {}});
    }

    std::variant<CommandList, RhiError> RecordFrame(Queue& queue, AcquiredImage& image,
                                                    const ClearColor& color)
    {
        auto begun = queue.Begin();
        if (auto* error = std::get_if<RhiError>(&begun))
        {
            return std::move(*error);
        }
        auto& list = std::get<CommandList>(begun);
        if (auto error = BeginColorTarget(list, image))
        {
            return std::move(*error);
        }
        if (auto error = FinishClear(list, image, color))
        {
            return std::move(*error);
        }
        return std::move(list);
    }

    // Retries an acquire that found no image in time.
    std::variant<AcquiredImage, RhiError> AcquireImage(Swapchain& swapchain, const char* test)
    {
        for (unsigned attempt = 0; attempt < kAcquireAttempts; ++attempt)
        {
            auto acquired = swapchain.Acquire(kAcquireTimeoutNs);
            if (auto* image = std::get_if<AcquiredImage>(&acquired))
            {
                PrintAcquired(*image);
                return std::move(*image);
            }
            if (auto* error = std::get_if<RhiError>(&acquired))
            {
                return std::move(*error);
            }
            if (std::get<AcquireStatus>(acquired) == AcquireStatus::OutOfDate)
            {
                return RhiError{test, "the swapchain is out of date", {}};
            }
        }
        return RhiError{test, "no swapchain image became available", {}};
    }

    std::optional<RhiError> WaitForPoint(Queue& queue, SyncPoint point)
    {
        const auto waited = queue.Wait(point, kFrameWaitNs);
        if (const auto* error = std::get_if<RhiError>(&waited))
        {
            return *error;
        }
        if (std::get<CompletionStatus>(waited) != CompletionStatus::Completed)
        {
            return RhiError{"wait for graphics", "the submitted point did not complete", {}};
        }
        return {};
    }

    bool PresentClear(WindowContext& window, bool cyan, bool wait, uint64_t expectedPoint)
    {
        auto acquired = AcquireImage(window.swapchain, "present test frame");
        if (const auto* error = std::get_if<RhiError>(&acquired))
        {
            PrintWindowError(*error);
            return false;
        }
        auto& image = std::get<AcquiredImage>(acquired);
        auto recorded = RecordFrame(window.queue, image, cyan ? kCyan : kRed);
        if (const auto* error = std::get_if<RhiError>(&recorded))
        {
            PrintWindowError(*error);
            return false;
        }
        auto submitted = TakeSubmitted(
            window.queue.Submit(std::get<CommandList>(std::move(recorded)), std::move(image)));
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
        if (*status == PresentStatus::OutOfDate)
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

    bool RunClearSequence(WindowContext& window, uint64_t expectedFirstPoint)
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
}
