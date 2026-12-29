#pragma once

#include "D3D12Native.h"

#include <origo/rhi/AdapterInfo.h>
#include <origo/rhi/Bindless.h>
#include <origo/rhi/RhiError.h>

#include <dxgi1_6.h>

#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace origo::rhi::d3d12
{
    constexpr D3D_FEATURE_LEVEL kMinimumFeatureLevel = D3D_FEATURE_LEVEL_11_0;

    [[nodiscard]] std::string ToUtf8(const wchar_t* text);

    // One adapter of the latest DXGI enumeration.
    struct Adapter
    {
        ComPtr<IDXGIAdapter1> adapter;
        AdapterInfo info;
        bool software = false;
    };

    // Lists every DXGI adapter with its name, LUID and kind. Enumeration repeats when the adapter
    // set changes meanwhile, and a stale factory is replaced first.
    [[nodiscard]] std::variant<std::vector<Adapter>, RhiError>
    EnumerateDxgiAdapters(ComPtr<IDXGIFactory6>& factory, UINT factoryFlags);

    // Creates a temporary device on a hardware adapter and records the capabilities it lacks and
    // the adapter facts that need a device. A native query failure is an error.
    [[nodiscard]] std::optional<RhiError> ProbeAdapter(ID3D12DeviceFactory& devices,
                                                       Adapter& adapter, bool presentation,
                                                       std::vector<std::string>& reasons,
                                                       bool debugLayer, const BindlessDesc* request,
                                                       std::optional<MeshShaderLimits>& meshLimits);

#if ORIGO_RHI_HAS_WIN32_SURFACE
    constexpr D3D12_FORMAT_SUPPORT1 kPresentationColorSupport =
        D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_RENDER_TARGET |
        D3D12_FORMAT_SUPPORT1_DISPLAY;
#endif
}
