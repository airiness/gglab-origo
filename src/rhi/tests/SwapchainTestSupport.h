#pragma once

#include "TestExitCode.h"

#include <origo/rhi/Instance.h>
#include <origo/rhi/Swapchain.h>

#include <array>
#include <cstdint>
#include <optional>
#include <variant>

namespace origo::rhi::tests
{
    using ClearColor = std::array<float, 4>;
    inline constexpr ClearColor kRed{1.0f, 0.0f, 0.0f, 1.0f};
    inline constexpr Extent2D kClientExtent{640, 360};

    struct WindowContext
    {
        Queue& queue;
        Swapchain& swapchain;
        BackendKind backend;
    };

    struct ImageRecord
    {
        uint64_t acquisition;
        uint64_t generation;
        uint32_t index;
        uint64_t timelineValue;
    };

    ExitCode PrintWindowError(const RhiError& error);
    void PrintAdapter(const Instance& instance, const AdapterInfo& adapter);
    const char* GetFormatName(TextureFormat format);
    const char* GetPresentModeName(PresentMode mode);
    void PrintAcquired(const AcquiredImage& image);
    void PrintSwapchain(const SwapchainInfo& info);
    ImageRecord DescribeImage(const PresentableImage& image, SyncPoint point);
    bool IsUsageError(const RhiError* error);

    std::optional<RhiError> BeginColorTarget(CommandList& list, const AcquiredImage& image);
    std::optional<RhiError> FinishClear(CommandList& list, const AcquiredImage& image,
                                        const ClearColor& color,
                                        const GraphicsPipelineHandle* draw = nullptr,
                                        Extent2D extent = {});
    std::variant<CommandList, RhiError> RecordFrame(Queue& queue, AcquiredImage& image,
                                                    const ClearColor& color);
    std::variant<AcquiredImage, RhiError> AcquireImage(Swapchain& swapchain, const char* test);
    std::optional<RhiError> WaitForPoint(Queue& queue, SyncPoint point);
    bool PresentClear(WindowContext& window, bool cyan, bool wait, uint64_t expectedPoint = 0);
    bool RunClearSequence(WindowContext& window, uint64_t expectedFirstPoint = 0);
}
