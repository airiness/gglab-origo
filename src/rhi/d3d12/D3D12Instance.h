#pragma once

#include "Backend.h"
#include "D3D12Adapters.h"
#include "D3D12Diagnostics.h"

namespace origo::rhi::d3d12
{
#if ORIGO_RHI_HAS_WIN32_SURFACE
    struct Surface final : detail::SurfaceBackend
    {
        explicit Surface(HWND window) : window(window) {}
        HWND window;
    };
#endif

    struct Instance final : detail::InstanceBackend
    {
        ~Instance() override;

        const std::vector<BackendDetail>& GetBackendDetails() const override { return details; }
        std::variant<std::vector<AdapterCandidate>, RhiError>
        Enumerate(const detail::SurfaceBackend* surface) override;
        std::variant<std::vector<AdapterCandidate>, RhiError>
        EnumerateBindless(const detail::SurfaceBackend* surface,
                          const BindlessDesc& request) override;
        std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
        CreateDevice(uint32_t index, const detail::SurfaceBackend* surface) override;
        std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
        CreateBindlessDevice(uint32_t index, const detail::SurfaceBackend* surface,
                             const BindlessDesc& request) override;
#if ORIGO_RHI_HAS_WIN32_SURFACE
        std::variant<std::unique_ptr<detail::SurfaceBackend>, RhiError>
        CreateSurface(const detail::WindowBorrow& window) override;
#endif
        void RetainNativeUntilExit() override { retainUntilExit = true; }

        // This instance's own device factory. It does not store devices as the adapter's
        // process-wide singleton, so every device it creates is separate from other Devices and
        // from the host's own D3D12CreateDevice calls, including when one is removed.
        DxgiDiagnostics diagnostics;
        ComPtr<ID3D12DeviceFactory> devices;
        ComPtr<IDXGIFactory6> factory;
        std::vector<BackendDetail> details;
        std::vector<Adapter> adapters;
#if ORIGO_RHI_HAS_WIN32_SURFACE
        bool presentation = false;
#endif
        bool retainUntilExit = false;

    private:
        std::variant<std::vector<AdapterCandidate>, RhiError>
        EnumerateAdapters(const detail::SurfaceBackend* surface, const BindlessDesc* request);
        std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
        CreateDevice(uint32_t index, const detail::SurfaceBackend* surface,
                     const BindlessDesc* request);
    };
}
