#pragma once

#include "ExitCode.h"

#include <origo/rhi/Instance.h>

#include <array>

namespace origo::sandbox
{
    using ClearColor = std::array<float, 4>;
    using ClearPair = std::array<ClearColor, 2>;

    constexpr rhi::TextureDesc kCaptureTarget{7, 5};

    // Clears the whole target and leaves it in `after`. The window and offscreen paths both
    // record their frames with it.
    std::optional<rhi::RhiError> RecordClear(rhi::CommandList& list,
                                             const rhi::AcquiredImage& image,
                                             rhi::ImageLayout before, rhi::ImageLayout after,
                                             const ClearColor& color);

    // The UUID, or "luid:" and the LUID for an adapter without one.
    std::string FormatAdapterIdentity(const rhi::AdapterInfo& adapter);
    void ReportCaptureError(const rhi::RhiError& error, std::optional<size_t> frameIndex = {});
    ExitCode CaptureFrames(const rhi::Instance& instance, rhi::Device& device,
                           const ClearPair& colors, uint32_t rowAlignment);
}
