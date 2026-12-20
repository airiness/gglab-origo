#include "D3D12Device.h"

#include "D3D12Results.h"

#include <origo/core/DevAssert.h>

#include <D3D12MemAlloc.h>

#include <cstdio>

namespace origo::rhi::d3d12
{
    Device::Device(Instance& instance) : instance(instance)
    {
    }

    std::optional<RhiError> Device::InitializeAllocator(IDXGIAdapter& adapter)
    {
        const D3D12MA::ALLOCATOR_DESC desc{.pDevice = device.Get(), .pAdapter = &adapter};
        const auto result = D3D12MA::CreateAllocator(&desc, &allocator);
        if (FAILED(result))
        {
            return Error("D3D12MA::CreateAllocator", "logical device", result);
        }
        return {};
    }

    RhiError Device::Error(const char* operation, const char* context, HRESULT result,
                           bool executionMayHaveStarted) const
    {
        return ClassifyFailure(operation, context, result, device->GetDeviceRemovedReason(),
                               executionMayHaveStarted);
    }

    RhiError Device::ReadError(const char* operation, const char* context, HRESULT result,
                               RhiErrorKind& failureKind) const
    {
        const auto removal = device->GetDeviceRemovedReason();
        failureKind =
            IsDeviceLost(result, removal) ? RhiErrorKind::DeviceLost : RhiErrorKind::Backend;
        return ClassifyFailure(operation, context, result, removal);
    }

    Device::~Device()
    {
        if (retainNative)
        {
            static_cast<void>(allocator.Detach());
            static_cast<void>(device.Detach());
            std::fputs("Retained D3D12 device until process exit\n", stderr);
            return;
        }
#if ORIGO_DEVELOPMENT_BUILD
        if (allocator)
        {
            D3D12MA::TotalStatistics statistics{};
            allocator->CalculateStatistics(&statistics);
            ORIGO_DEV_ASSERT(statistics.Total.Stats.AllocationCount == 0);
        }
#endif
        // Include allocator teardown in the device's InfoQueue report.
        allocator.Reset();
    }

    detail::ComputeLimits Device::GetComputeLimits() const
    {
        constexpr auto maxGroups = D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
        return {
            {D3D12_CS_THREAD_GROUP_MAX_X, D3D12_CS_THREAD_GROUP_MAX_Y, D3D12_CS_THREAD_GROUP_MAX_Z},
            D3D12_CS_THREAD_GROUP_MAX_THREADS_PER_GROUP,
            {maxGroups, maxGroups, maxGroups}};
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
