#pragma once

#include <origo/rhi/RhiError.h>

namespace origo::render::detail
{
    // No scene submission, frame reuse or observation mapping may continue after either fault.
    [[nodiscard]] inline bool RequiresQuarantine(const rhi::RhiError& error) noexcept
    {
        return error.kind == rhi::RhiErrorKind::DeviceLost ||
               error.kind == rhi::RhiErrorKind::ExecutionUnknown;
    }
}
