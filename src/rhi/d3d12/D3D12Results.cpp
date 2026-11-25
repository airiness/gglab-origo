#include "D3D12Results.h"

#include <dxgi.h>

#include <format>
#include <utility>

namespace origo::rhi::d3d12
{
    BackendCode Code(HRESULT result)
    {
        const auto value = static_cast<int32_t>(result);
        return {"HRESULT", value, std::format("HRESULT 0x{:08X}", static_cast<uint32_t>(value))};
    }

    RhiError ClassifyFailure(const char* operation, std::string context, HRESULT result,
                             HRESULT removalReason, bool executionMayHaveStarted)
    {
        if (FAILED(removalReason))
        {
            context += "; device removal reason: " + Code(removalReason).text;
        }
        if (FAILED(removalReason) || result == DXGI_ERROR_DEVICE_REMOVED ||
            result == DXGI_ERROR_DEVICE_RESET)
        {
            return {operation, std::move(context), Code(result), RhiErrorKind::DeviceLost};
        }
        return {operation, std::move(context), Code(result),
                executionMayHaveStarted ? RhiErrorKind::ExecutionUnknown : RhiErrorKind::Backend};
    }
}
