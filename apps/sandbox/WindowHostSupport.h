#pragma once

#include "ClearCapture.h"

#include <origo/rhi/Swapchain.h>

#include <array>
#include <cstdint>
#include <optional>
#include <variant>

namespace origo::sandbox
{
    // Shared by the normal window loop and the scripted window tests.
    inline constexpr ClearColor kRed{1.0f, 0.0f, 0.0f, 1.0f};
    inline constexpr ClearColor kCyan{0.0f, 1.0f, 1.0f, 1.0f};
    inline constexpr uint64_t kAcquireTimeoutNs = 50'000'000;
    inline constexpr uint64_t kFrameWaitNs = 5'000'000'000;

    // The recorder's frames in flight. Each slot keeps the last point its frame submitted.
    struct FrameSlots
    {
        std::array<std::optional<rhi::SyncPoint>, 2> lastUse;
        uint64_t serial = 0;
    };

    enum class FrameOutcome
    {
        Presented,
        Suboptimal,
        // No image was available in time.
        Retry,
        Rebuild
    };

    // What the log reports about an image after its token has been presented.
    struct ImageRecord
    {
        uint64_t acquisition;
        uint64_t generation;
        uint32_t index;
        uint64_t timelineValue;
    };

    bool PumpMessages();
    ExitCode PrintWindowError(const rhi::RhiError& error);
    void PrintSwapchain(const rhi::SwapchainInfo& info);
    void PrintAcquired(const rhi::AcquiredImage& image);
    [[nodiscard]] ImageRecord DescribeImage(const rhi::PresentableImage& image,
                                            rhi::SyncPoint point);
    void PrintPresented(const char* color, const ImageRecord& image);
    void PrintReturned(const ImageRecord& image, rhi::PresentStatus status);
    [[nodiscard]] bool IsUsageError(const rhi::RhiError* error);

    // Begins a list and records the frame's clear into the acquired image.
    [[nodiscard]] std::variant<rhi::CommandList, rhi::RhiError>
    RecordFrame(rhi::Queue& queue, rhi::AcquiredImage& image, const ClearColor& color);
    // Throttles on the next frame slot, then acquires, records, submits and presents one frame.
    [[nodiscard]] std::variant<FrameOutcome, rhi::RhiError>
    RunFrame(rhi::Queue& queue, rhi::Swapchain& swapchain, FrameSlots& slots, bool cyan);
}
