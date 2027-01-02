#pragma once

#include "Backend.h"
#include "D3D12Diagnostics.h"
#include "D3D12Queue.h"

namespace D3D12MA
{
    class Allocator;
}

namespace origo::rhi::d3d12
{
    struct Instance;

    struct Device final : detail::DeviceBackend
    {
        explicit Device(Instance& instance);
        ~Device() override;
        [[nodiscard]] std::optional<RhiError> InitializeAllocator(IDXGIAdapter& adapter);
        [[nodiscard]] std::optional<RhiError> CheckDepthAttachmentSupport() const;

        detail::QueueBackend& Graphics() override { return graphics; }
        detail::ComputeLimits GetComputeLimits() const override;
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
        CreateBuffer(const BufferDesc& desc) override;
#if ORIGO_RHI_HAS_WIN32_SURFACE
        std::variant<std::unique_ptr<detail::SwapchainBackend>, RhiError>
        CreateSwapchain(detail::SurfaceBackend&, const SwapchainDesc&) override;
#endif
        void RetainNativeUntilExit() override { retainNative = true; }
        [[nodiscard]] RhiError Error(const char* operation, const char* context, HRESULT result,
                                     bool executionMayHaveStarted = false) const;
        [[nodiscard]] RhiError ReadError(const char* operation, const char* context, HRESULT result,
                                         RhiErrorKind& failureKind) const;

        Instance& instance;
        ComPtr<ID3D12Device10> device;
        ComPtr<D3D12MA::Allocator> allocator;
        bool retainNative = false;
        DeviceDiagnostics diagnostics{"device"};
        GraphicsQueue graphics{*this};
    };
}
