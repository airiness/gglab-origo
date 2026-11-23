#include "D3D12Device.h"

#include "D3D12Instance.h"

#include <cstdio>
#include <utility>

namespace origo::rhi::d3d12
{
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

    std::variant<std::unique_ptr<detail::SwapchainBackend>, RhiError>
    Device::CreateSwapchain(detail::SurfaceBackend&, const SwapchainDesc&)
    {
        return RhiError{"create swapchain", "D3D12 presentation is not implemented", {}};
    }

    std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
    Instance::CreateDevice(uint32_t index, const detail::SurfaceBackend* surface,
                           const std::optional<TextureDesc>& colorReadback)
    {
        if (surface)
        {
            return RhiError{"create device", "D3D12 presentation is not implemented", {}};
        }
        const auto& adapter = adapters[index];
        if (adapter.software)
        {
            return AdapterRejection{{"software adapter"}};
        }
        auto state = std::make_unique<Device>();
        HRESULT result = devices->CreateDevice(adapter.adapter.Get(), kMinimumFeatureLevel,
                                               IID_PPV_ARGS(&state->device));
        if (FAILED(result))
        {
            return RhiError{"ID3D12DeviceFactory::CreateDevice", adapter.info.name, Code(result)};
        }
        if (diagnostics.FactoryFlags())
        {
            if (auto error = state->diagnostics.Start(*state->device.Get()))
            {
                return std::move(*error);
            }
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS12 options{};
        result = state->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options,
                                                    sizeof(options));
        if (FAILED(result))
        {
            return state->Error("ID3D12Device::CheckFeatureSupport", "Enhanced Barriers", result);
        }
        if (!options.EnhancedBarriersSupported)
        {
            return AdapterRejection{{"Enhanced Barriers unavailable"}};
        }
        if (colorReadback)
        {
            auto footprint = detail::DescribeCopyFootprint(*state, *colorReadback, 1);
            if (auto* error = std::get_if<RhiError>(&footprint))
            {
                return AdapterRejection{{std::move(error->message)}};
            }
            D3D12_FEATURE_DATA_FORMAT_SUPPORT format{DXGI_FORMAT_R8G8B8A8_UNORM};
            result = state->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &format,
                                                        sizeof(format));
            if (FAILED(result))
            {
                return state->Error("ID3D12Device::CheckFeatureSupport", "RGBA8_UNORM support",
                                    result);
            }
            constexpr auto kRequired =
                D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
            if ((format.Support1 & kRequired) != kRequired)
            {
                return AdapterRejection{{"RGBA8_UNORM render target unavailable"}};
            }
            auto allocation =
                state->CreateReadbackBuffer(std::get<CopyFootprint>(footprint).sizeBytes);
            if (auto* error = std::get_if<RhiError>(&allocation))
            {
                return std::move(*error);
            }
        }

        auto& graphics = state->graphics;
        D3D12_COMMAND_QUEUE_DESC desc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
        result = state->device->CreateCommandQueue(&desc, IID_PPV_ARGS(&graphics.queue));
        if (FAILED(result))
        {
            return state->Error("ID3D12Device::CreateCommandQueue", "direct queue", result);
        }
        result =
            state->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&graphics.fence));
        if (FAILED(result))
        {
            return state->Error("ID3D12Device::CreateFence", "graphics fence", result);
        }
        graphics.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!graphics.event)
        {
            return state->Error("CreateEventW", "graphics fence event",
                                HRESULT_FROM_WIN32(GetLastError()));
        }
        return detail::CreatedDevice{std::move(state), adapter.info};
    }
}
