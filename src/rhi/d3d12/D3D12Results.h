#pragma once

#include "D3D12Native.h"

#include <origo/rhi/RhiError.h>

namespace origo::rhi::d3d12
{
    // "HRESULT 0x887A0005": hexadecimal, as Windows documents its codes.
    [[nodiscard]] BackendCode Code(HRESULT result);
    [[nodiscard]] bool IsDeviceLost(HRESULT result, HRESULT removalReason) noexcept;
    [[nodiscard]] RhiError ClassifyFailure(const char* operation, std::string context,
                                           HRESULT result, HRESULT removalReason,
                                           bool executionMayHaveStarted = false);
}
