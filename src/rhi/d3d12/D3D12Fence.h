#pragma once

#include "D3D12Native.h"

#include <origo/rhi/Queue.h>

namespace origo::rhi::d3d12
{
    constexpr HRESULT kCompletionTimeout = HRESULT_FROM_WIN32(WAIT_TIMEOUT);

    struct Device;

    [[nodiscard]] std::variant<uint64_t, RhiError> InterpretCompletedValue(uint64_t value,
                                                                           HRESULT removalReason);
    [[nodiscard]] std::variant<uint64_t, RhiError> QueryFence(Device& owner, ID3D12Fence& fence);
    [[nodiscard]] std::variant<CompletionStatus, RhiError>
    WaitForFence(Device& owner, ID3D12Fence& fence, HANDLE event, uint64_t value,
                 uint64_t timeoutNs, const char* context);
}
