#pragma once

#include "D3D12Native.h"

#include <origo/rhi/RhiError.h>

#include <d3d12sdklayers.h>
#include <dxgi1_3.h>
#include <dxgidebug.h>

#include <optional>

namespace origo::rhi::d3d12
{
    // Opt-in native diagnostics for the sandbox and verification programs. Keep the queue
    // alive until after the objects its messages describe have been cleaned up.
    struct DeviceDiagnostics
    {
        explicit DeviceDiagnostics(const char* scope) : scope(scope) {}
        ~DeviceDiagnostics();
        [[nodiscard]] std::optional<RhiError> Start(ID3D12Device& device);

        const char* scope;
        ComPtr<ID3D12InfoQueue> messages;
    };

    struct DxgiDiagnostics
    {
        ~DxgiDiagnostics();
        [[nodiscard]] std::optional<RhiError> Start(ID3D12DeviceFactory& devices);
        [[nodiscard]] UINT FactoryFlags() const { return messages ? DXGI_CREATE_FACTORY_DEBUG : 0; }

        ComPtr<IDXGIInfoQueue> messages;
    };
}
