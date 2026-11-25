#include "D3D12Fence.h"

#include "D3D12Device.h"
#include "D3D12Results.h"

#include <dxgi.h>

#include <algorithm>
#include <chrono>
#include <utility>

namespace origo::rhi::d3d12
{
    std::variant<uint64_t, RhiError> InterpretCompletedValue(uint64_t value, HRESULT removalReason)
    {
        if (value == UINT64_MAX)
        {
            return ClassifyFailure("ID3D12Fence::GetCompletedValue", "graphics fence",
                                   DXGI_ERROR_DEVICE_REMOVED, removalReason);
        }
        return value;
    }

    std::variant<uint64_t, RhiError> QueryFence(Device& owner, ID3D12Fence& fence)
    {
        const uint64_t value = fence.GetCompletedValue();
        return InterpretCompletedValue(
            value, value == UINT64_MAX ? owner.device->GetDeviceRemovedReason() : S_OK);
    }

    std::variant<CompletionStatus, RhiError> WaitForFence(Device& owner, ID3D12Fence& fence,
                                                          HANDLE event, uint64_t value,
                                                          uint64_t timeoutNs, const char* context)
    {
        using namespace std::chrono;
        const auto start = steady_clock::now();
        bool registered = false;
        for (;;)
        {
            auto observed = QueryFence(owner, fence);
            if (auto* error = std::get_if<RhiError>(&observed))
            {
                return std::move(*error);
            }
            if (std::get<uint64_t>(observed) >= value)
            {
                return CompletionStatus::Completed;
            }
            const auto elapsed = static_cast<uint64_t>(
                duration_cast<nanoseconds>(steady_clock::now() - start).count());
            if (elapsed >= timeoutNs)
            {
                return CompletionStatus::Timeout;
            }
            if (!registered)
            {
                const auto result = fence.SetEventOnCompletion(value, event);
                if (FAILED(result))
                {
                    return owner.Error("ID3D12Fence::SetEventOnCompletion", context, result);
                }
                registered = true;
                continue;
            }
            constexpr uint64_t kNsPerMs = 1'000'000;
            const uint64_t remaining = timeoutNs - elapsed;
            const uint64_t milliseconds = (remaining - 1) / kNsPerMs + 1;
            const auto waitTime =
                static_cast<DWORD>(std::min<uint64_t>(milliseconds, INFINITE - 1));
            if (WaitForSingleObject(event, waitTime) == WAIT_FAILED)
            {
                return owner.Error("WaitForSingleObject", context,
                                   HRESULT_FROM_WIN32(GetLastError()));
            }
            // An earlier timed-out wait can signal the same event. The fence is authoritative.
        }
    }
}
