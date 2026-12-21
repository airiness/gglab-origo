#pragma once

#include "ExitCode.h"

#include <origo/rhi/Instance.h>
#include <origo/rhi/Swapchain.h>

#include <array>

namespace origo::sandbox
{
    using ClearColor = std::array<float, 4>;
    using ClearPair = std::array<ClearColor, 2>;
    inline constexpr ClearColor kBlack{0, 0, 0, 1};
    inline constexpr rhi::TextureFormat kCaptureFormat = rhi::TextureFormat::Rgba8Unorm;

    enum class CaptureExecution
    {
        Manual,
        Graph
    };

    enum class TriangleTiming
    {
        Off,
        Graph,
        Draw,
        All
    };

    struct ColorDraw
    {
        rhi::GraphicsPipelineHandle pipeline;
        rhi::Extent2D extent;
    };

    // Clears the acquired image, optionally draws into it, and prepares it for presentation.
    std::optional<rhi::RhiError> RecordWindowFrame(rhi::CommandList& list,
                                                   const rhi::AcquiredImage& image,
                                                   const ClearColor& color,
                                                   const std::optional<ColorDraw>& draw);

    void ReportCaptureError(const rhi::RhiError& error, std::optional<size_t> frameIndex = {});
    ExitCode CaptureFrames(const rhi::Instance& instance, rhi::Device& device,
                           std::span<const ClearColor> colors, uint32_t rowAlignment,
                           std::optional<rhi::GraphicsPipelineHandle> pipeline = {},
                           CaptureExecution execution = CaptureExecution::Manual,
                           TriangleTiming timing = TriangleTiming::Off);
}
