#pragma once

#include "../Backend.h"
#include "D3D12Diagnostics.h"
#include "D3D12Queue.h"

namespace origo::rhi::d3d12
{
    struct Instance;

    struct Device final : detail::DeviceBackend
    {
        explicit Device(Instance& instance) : instance(instance) {}
        ~Device() override;

        detail::QueueBackend& Graphics() override { return graphics; }
        Extent2D MaxColorExtent() const override;
        uint64_t MaxBufferSize() const override;
        uint32_t CopyRowAlignment() const override { return D3D12_TEXTURE_DATA_PITCH_ALIGNMENT; }
        uint32_t CopyOffsetAlignment() const override
        {
            return D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
        }
        uint32_t MaxCopyRowPitch() const override { return UINT32_MAX; }
        std::variant<std::unique_ptr<detail::TextureBackend>, RhiError>
        CreateTexture(const TextureDesc& desc) override;
        std::variant<std::unique_ptr<detail::BufferBackend>, RhiError>
        CreateReadbackBuffer(uint64_t size) override;
        std::variant<std::unique_ptr<detail::SwapchainBackend>, RhiError>
        CreateSwapchain(detail::SurfaceBackend&, const SwapchainDesc&) override;
        void RetainNativeUntilExit() override { retainNative = true; }
        [[nodiscard]] RhiError Error(const char* operation, const char* context, HRESULT result,
                                     bool executionMayHaveStarted = false) const;

        Instance& instance;
        ComPtr<ID3D12Device10> device;
        bool retainNative = false;
        DeviceDiagnostics diagnostics{"device"};
        GraphicsQueue graphics{*this};
    };
}
