#pragma once

#include "ExitCode.h"

#include <origo/rhi/Device.h>

#include <array>

namespace origo::sandbox
{
    using ClearColor = std::array<float, 4>;
    using ClearPair = std::array<ClearColor, 2>;

    constexpr rhi::TextureDesc kCaptureTarget{7, 5};

    // Clears the whole target and leaves it in `after`. The window and offscreen paths both
    // record their frames with it.
    std::optional<rhi::RhiError> RecordClear(rhi::CommandList& list, const rhi::Texture& target,
                                             rhi::ImageLayout before, rhi::ImageLayout after,
                                             const ClearColor& color);

    std::string FormatVersion(rhi::ApiVersion version);
    std::string FormatUuid(const rhi::AdapterUuid& uuid);
    // Hexadecimal bytes in memory order.
    std::string FormatLuid(const rhi::AdapterLuid& luid);
    void ReportCaptureError(const rhi::RhiError& error, std::optional<size_t> frameIndex = {});
    ExitCode CaptureFrames(rhi::Device& device, const ClearPair& colors, uint32_t rowAlignment);
}
