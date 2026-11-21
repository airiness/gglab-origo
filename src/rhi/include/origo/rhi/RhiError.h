#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace origo::rhi
{
    enum class RhiErrorKind
    {
        Backend,
        InvalidUsage,
        DeviceLost,
        ExecutionUnknown
    };

    struct RhiError
    {
        std::string operation;
        std::string message;
        std::optional<int32_t> backendCode;
        RhiErrorKind kind = RhiErrorKind::Backend;
    };
}
