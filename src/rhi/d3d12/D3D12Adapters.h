#pragma once

#include <origo/rhi/AdapterInfo.h>
#include <origo/rhi/RhiError.h>
#include <origo/rhi/Texture.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace origo::rhi::d3d12
{
    using Microsoft::WRL::ComPtr;
    constexpr D3D_FEATURE_LEVEL kMinimumFeatureLevel = D3D_FEATURE_LEVEL_11_0;

    // "HRESULT 0x887A0005": hexadecimal, as Windows documents its codes.
    [[nodiscard]] BackendCode Code(HRESULT result);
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
    [[nodiscard]] std::optional<RhiError>
    ProbeAdapter(ID3D12DeviceFactory& devices, Adapter& adapter,
                 const std::optional<TextureDesc>& colorReadback, bool presentation,
                 std::vector<std::string>& reasons, bool debugLayer);

    [[nodiscard]] inline D3D12_FORMAT_SUPPORT1 RequiredColorSupport(bool presentation)
    {
        const auto color = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
        return presentation ? color | D3D12_FORMAT_SUPPORT1_DISPLAY : color;
    }
}
