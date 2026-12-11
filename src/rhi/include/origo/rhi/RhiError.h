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
        ExecutionUnknown,
        OutOfDescriptors
    };

    // A native result code, named and formatted by the backend that reported it. Shared code only
    // carries it into reports.
    struct BackendCode
    {
        // The native result type, such as "VkResult" or "HRESULT".
        std::string type;
        int32_t value = 0;
        // The code as the native API documents it, such as "VkResult -4" or "HRESULT 0x887A0005".
        std::string text;
    };

    struct RhiError
    {
        std::string operation;
        std::string message;
        std::optional<BackendCode> backendCode;
        RhiErrorKind kind = RhiErrorKind::Backend;
    };

    // Appends the backend-provided code text when present.
    [[nodiscard]] std::string FormatError(const RhiError& error);
}
