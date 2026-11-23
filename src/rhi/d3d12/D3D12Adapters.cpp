#include "D3D12Diagnostics.h"

// Defines the DXCore attribute GUIDs in this translation unit.
#include <initguid.h>

#include <dxcore.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        using d3d12::ComPtr;

        constexpr unsigned kMaxEnumerationAttempts = 4;

        using AdapterKinds = std::vector<std::pair<AdapterLuid, AdapterKind>>;

        AdapterLuid ToLuid(const LUID& luid)
        {
            // Windows is little-endian, so the bytes are LowPart and then HighPart, each
            // little-endian: the layout Vulkan reports in deviceLUID.
            AdapterLuid bytes{};
            static_assert(sizeof(luid) == sizeof(bytes));
            std::memcpy(bytes.data(), &luid, sizeof(luid));
            return bytes;
        }

        std::string FormatFeatureLevel(D3D_FEATURE_LEVEL level)
        {
            return std::format("{}_{}", (level >> 12) & 0xF, (level >> 8) & 0xF);
        }

        // DXCore reports whether a hardware D3D12 graphics adapter is integrated. DXGI has no such
        // flag, so the two lists are joined by LUID. An adapter that DXCore does not describe
        // stays Other.
        AdapterKinds QueryAdapterKinds()
        {
            AdapterKinds kinds;
            ComPtr<IDXCoreAdapterFactory> factory;
            ComPtr<IDXCoreAdapterList> list;
            if (FAILED(DXCoreCreateAdapterFactory(IID_PPV_ARGS(&factory))) ||
                FAILED(factory->CreateAdapterList(1, &DXCORE_ADAPTER_ATTRIBUTE_D3D12_GRAPHICS,
                                                  IID_PPV_ARGS(&list))))
            {
                return kinds;
            }
            for (uint32_t index = 0; index < list->GetAdapterCount(); ++index)
            {
                ComPtr<IDXCoreAdapter> adapter;
                LUID luid{};
                bool hardware = false;
                bool integrated = false;
                if (FAILED(list->GetAdapter(index, IID_PPV_ARGS(&adapter))) ||
                    !adapter->IsPropertySupported(DXCoreAdapterProperty::InstanceLuid) ||
                    !adapter->IsPropertySupported(DXCoreAdapterProperty::IsHardware) ||
                    !adapter->IsPropertySupported(DXCoreAdapterProperty::IsIntegrated) ||
                    FAILED(adapter->GetProperty(DXCoreAdapterProperty::InstanceLuid, sizeof(luid),
                                                &luid)) ||
                    FAILED(adapter->GetProperty(DXCoreAdapterProperty::IsHardware, sizeof(hardware),
                                                &hardware)) ||
                    FAILED(adapter->GetProperty(DXCoreAdapterProperty::IsIntegrated,
                                                sizeof(integrated), &integrated)) ||
                    !hardware)
                {
                    continue;
                }
                kinds.emplace_back(ToLuid(luid),
                                   integrated ? AdapterKind::Integrated : AdapterKind::Discrete);
            }
            return kinds;
        }

        d3d12::Adapter Describe(ComPtr<IDXGIAdapter1> native, const DXGI_ADAPTER_DESC1& desc,
                                const AdapterKinds& kinds)
        {
            d3d12::Adapter adapter{
                std::move(native), {}, (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0};
            AdapterInfo& info = adapter.info;
            info.name = d3d12::ToUtf8(desc.Description);
            info.deviceLuid = ToLuid(desc.AdapterLuid);
            if (!adapter.software)
            {
                const auto kind =
                    std::ranges::find(kinds, *info.deviceLuid, &AdapterKinds::value_type::first);
                if (kind != kinds.end())
                {
                    info.kind = kind->second;
                }
            }
            info.backendDetails.push_back(
                {"vendorId", "Vendor ID", std::format("0x{:04x}", desc.VendorId)});
            info.backendDetails.push_back(
                {"deviceId", "Device ID", std::format("0x{:04x}", desc.DeviceId)});
            // DXGI reports the user-mode driver version through this query.
            LARGE_INTEGER driver{};
            if (SUCCEEDED(adapter.adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)))
            {
                info.backendDetails.push_back(
                    {"driverVersion", "Driver version",
                     std::format("{}.{}.{}.{}", HIWORD(driver.HighPart), LOWORD(driver.HighPart),
                                 HIWORD(driver.LowPart), LOWORD(driver.LowPart))});
            }
            return adapter;
        }
    }

    BackendCode d3d12::Code(HRESULT result)
    {
        const auto value = static_cast<int32_t>(result);
        return {"HRESULT", value, std::format("HRESULT 0x{:08X}", static_cast<uint32_t>(value))};
    }

    std::string d3d12::ToUtf8(const wchar_t* text)
    {
        const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
        if (size <= 1)
        {
            return {};
        }
        std::string utf8(static_cast<size_t>(size - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8.data(), size, nullptr, nullptr);
        return utf8;
    }

    std::variant<std::vector<d3d12::Adapter>, RhiError>
    d3d12::EnumerateDxgiAdapters(ComPtr<IDXGIFactory6>& factory, UINT factoryFlags)
    {
        for (unsigned attempt = 0; attempt < kMaxEnumerationAttempts; ++attempt)
        {
            if (!factory->IsCurrent())
            {
                ComPtr<IDXGIFactory6> fresh;
                const HRESULT result = CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&fresh));
                if (FAILED(result))
                {
                    return RhiError{"CreateDXGIFactory2", "adapter enumeration", Code(result)};
                }
                factory = std::move(fresh);
            }
            const auto kinds = QueryAdapterKinds();
            std::vector<Adapter> adapters;
            for (UINT index = 0;; ++index)
            {
                ComPtr<IDXGIAdapter1> native;
                HRESULT result = factory->EnumAdapters1(index, &native);
                if (result == DXGI_ERROR_NOT_FOUND)
                {
                    break;
                }
                if (FAILED(result))
                {
                    return RhiError{"IDXGIFactory1::EnumAdapters1", "adapter enumeration",
                                    Code(result)};
                }
                DXGI_ADAPTER_DESC1 desc{};
                result = native->GetDesc1(&desc);
                if (FAILED(result))
                {
                    return RhiError{"IDXGIAdapter1::GetDesc1", "adapter description", Code(result)};
                }
                adapters.push_back(Describe(std::move(native), desc, kinds));
            }
            // A factory lists the adapters present at its creation. Repeat if the set changed.
            if (factory->IsCurrent())
            {
                return adapters;
            }
        }
        return RhiError{"IDXGIFactory1::EnumAdapters1", "the adapter list kept changing", {}};
    }

    std::optional<RhiError> d3d12::ProbeAdapter(ID3D12DeviceFactory& devices, Adapter& adapter,
                                                const std::optional<TextureDesc>& colorReadback,
                                                bool presentation,
                                                std::vector<std::string>& reasons, bool debugLayer)
    {
        auto& info = adapter.info;
        ComPtr<ID3D12Device> device;
        HRESULT result = devices.CreateDevice(adapter.adapter.Get(), kMinimumFeatureLevel,
                                              IID_PPV_ARGS(&device));
        if (FAILED(result))
        {
            reasons.push_back("feature level " + FormatFeatureLevel(kMinimumFeatureLevel) +
                              " device unavailable (" + Code(result).text + ")");
            return {};
        }
        DeviceDiagnostics diagnostics("probe");
        if (debugLayer)
        {
            if (auto error = diagnostics.Start(*device.Get()))
            {
                return error;
            }
        }

        constexpr std::array kLevels{D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1,
                                     D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1,
                                     D3D_FEATURE_LEVEL_11_0};
        D3D12_FEATURE_DATA_FEATURE_LEVELS levels{static_cast<UINT>(kLevels.size()), kLevels.data()};
        result = device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &levels, sizeof(levels));
        if (FAILED(result))
        {
            return RhiError{"ID3D12Device::CheckFeatureSupport", "feature levels", Code(result)};
        }
        info.backendDetails.insert(info.backendDetails.begin(),
                                   {"featureLevel", "D3D12 feature level",
                                    FormatFeatureLevel(levels.MaxSupportedFeatureLevel)});

        // Memory architecture is reported only. It does not decide the adapter kind.
        D3D12_FEATURE_DATA_ARCHITECTURE1 architecture{};
        result = device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1, &architecture,
                                             sizeof(architecture));
        if (FAILED(result))
        {
            return RhiError{"ID3D12Device::CheckFeatureSupport", "memory architecture",
                            Code(result)};
        }
        info.backendDetails.push_back({"memoryArchitecture", "Memory architecture",
                                       architecture.CacheCoherentUMA ? "cache-coherent UMA"
                                       : architecture.UMA            ? "UMA"
                                                                     : "NUMA"});
        info.backendDetails.push_back(
            {"nodeCount", "Node count", std::to_string(device->GetNodeCount())});

        // Origo records barriers only with Enhanced Barriers. A runtime that does not know
        // OPTIONS12 does not support them either.
        D3D12_FEATURE_DATA_D3D12_OPTIONS12 options{};
        result =
            device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options, sizeof(options));
        if (FAILED(result) || !options.EnhancedBarriersSupported)
        {
            reasons.emplace_back("Enhanced Barriers unavailable");
        }

        if (presentation)
        {
            D3D12_COMMAND_QUEUE_DESC queueDesc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
            ComPtr<ID3D12CommandQueue> direct;
            result = device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&direct));
            if (FAILED(result))
            {
                reasons.emplace_back("direct queue unavailable (" + Code(result).text + ")");
            }
            // Rebuild and shutdown release back buffers after a private fence signalled behind
            // the queued presents completes.
            info.backendDetails.push_back(
                {"swapchainRetirement", "Swapchain retirement", "DXGI queue tail"});
        }

        if (colorReadback || presentation)
        {
            // Every D3D12 device has readback heaps and copies RGBA8 textures to buffers, so only
            // the render target needs a check.
            D3D12_FEATURE_DATA_FORMAT_SUPPORT format{DXGI_FORMAT_R8G8B8A8_UNORM};
            result =
                device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &format, sizeof(format));
            if (FAILED(result))
            {
                return RhiError{"ID3D12Device::CheckFeatureSupport", "RGBA8_UNORM support",
                                Code(result)};
            }
            const auto required = RequiredColorSupport(presentation);
            if ((format.Support1 & required) != required)
            {
                reasons.emplace_back(presentation ? "RGBA8_UNORM presentation unavailable"
                                                  : "RGBA8_UNORM render target unavailable");
            }
            if (colorReadback && (colorReadback->width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
                                  colorReadback->height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION))
            {
                reasons.emplace_back(std::to_string(colorReadback->width) + "x" +
                                     std::to_string(colorReadback->height) +
                                     " single-sample RGBA8_UNORM render target unavailable");
            }
        }
        return {};
    }
}
