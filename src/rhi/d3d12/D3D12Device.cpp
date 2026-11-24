#include "D3D12Device.h"

#include "D3D12Results.h"

#include <cstdio>

namespace origo::rhi::d3d12
{
    RhiError Device::Error(const char* operation, const char* context, HRESULT result,
                           bool executionMayHaveStarted) const
    {
        return ClassifyFailure(operation, context, result, device->GetDeviceRemovedReason(),
                               executionMayHaveStarted);
    }

    Device::~Device()
    {
        if (retainNative)
        {
            static_cast<void>(device.Detach());
            std::fputs("Retained D3D12 device until process exit\n", stderr);
        }
    }

    Extent2D Device::MaxColorExtent() const
    {
        return {D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION, D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION};
    }

    uint64_t Device::MaxBufferSize() const
    {
        return uint64_t{D3D12_REQ_RESOURCE_SIZE_IN_MEGABYTES_EXPRESSION_C_TERM} * 1024 * 1024;
    }
}
