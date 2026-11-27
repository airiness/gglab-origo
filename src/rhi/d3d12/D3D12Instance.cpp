#include "D3D12Instance.h"

#include "D3D12Bindless.h"
#include "D3D12Device.h"
#include "D3D12Results.h"

#include <bit>
#include <cstdio>
#include <format>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        // The D3D12SDKVersion the executable exports to select an Agility SDK runtime. Without the
        // export the loader uses the system runtime.
        std::optional<UINT> ReadRequestedSdkVersion()
        {
            const auto exported = GetProcAddress(GetModuleHandleW(nullptr), "D3D12SDKVersion");
            if (!exported)
            {
                return {};
            }
            return *std::bit_cast<const UINT*>(exported);
        }

        // Reports the runtime that was actually loaded, which can differ from the requested one.
        std::optional<RhiError> AddRuntimeDetails(std::vector<BackendDetail>& details)
        {
            const HMODULE core = GetModuleHandleW(L"D3D12Core.dll");
            if (!core)
            {
                return RhiError{"D3D12 runtime", "D3D12Core.dll is not loaded", {}};
            }
            const auto loaded = GetProcAddress(core, "D3D12SDKVersion");
            details.push_back(
                {"sdkVersion", "Loaded D3D12SDKVersion",
                 loaded ? std::to_string(*std::bit_cast<const UINT*>(loaded)) : "none"});

            constexpr DWORD kMaxModulePathChars = 32'768;
            std::wstring path(kMaxModulePathChars, L'\0');
            const DWORD length =
                GetModuleFileNameW(core, path.data(), static_cast<DWORD>(path.size()));
            if (length == 0 || length == path.size())
            {
                return RhiError{"GetModuleFileNameW", "D3D12Core.dll path",
                                d3d12::Code(HRESULT_FROM_WIN32(GetLastError()))};
            }
            path.resize(length);
            DWORD unused = 0;
            const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &unused);
            std::vector<std::byte> versionInfo(size);
            void* fixed = nullptr;
            UINT fixedSize = 0;
            if (size == 0 || !GetFileVersionInfoW(path.c_str(), 0, size, versionInfo.data()) ||
                !VerQueryValueW(versionInfo.data(), L"\\", &fixed, &fixedSize) ||
                fixedSize < sizeof(VS_FIXEDFILEINFO))
            {
                return RhiError{"GetFileVersionInfoW", "D3D12Core.dll file version", {}};
            }
            const auto& version = *static_cast<const VS_FIXEDFILEINFO*>(fixed);
            details.push_back(
                {"coreVersion", "D3D12Core version",
                 std::format("{}.{}.{}.{}", HIWORD(version.dwFileVersionMS),
                             LOWORD(version.dwFileVersionMS), HIWORD(version.dwFileVersionLS),
                             LOWORD(version.dwFileVersionLS))});
            details.push_back({"corePath", "D3D12Core path", d3d12::ToUtf8(path.c_str())});
            return {};
        }
    }

    d3d12::Instance::~Instance()
    {
        if (retainUntilExit)
        {
            static_cast<void>(factory.Detach());
            static_cast<void>(devices.Detach());
            std::fputs("Retained D3D12 instance until process exit\n", stderr);
        }
    }

    std::variant<std::unique_ptr<detail::InstanceBackend>, RhiError>
    detail::CreateD3D12Instance(const InstanceDesc& desc)
    {
        auto state = std::make_unique<d3d12::Instance>();
        state->presentation = desc.presentation;
        state->details.push_back(
            {"agilityPackage", "Agility SDK package", ORIGO_AGILITY_PACKAGE_VERSION});
        const auto requested = ReadRequestedSdkVersion();
        const auto requestedText = requested ? std::to_string(*requested) : std::string("none");
        state->details.push_back(
            {"requestedSdkVersion", "Requested D3D12SDKVersion", requestedText});
        // Getting a device factory loads the runtime that the executable's exports select.
        HRESULT result = D3D12GetInterface(CLSID_D3D12DeviceFactory, IID_PPV_ARGS(&state->devices));
        if (FAILED(result))
        {
            return RhiError{"D3D12GetInterface",
                            "no device factory for requested D3D12SDKVersion " + requestedText,
                            d3d12::Code(result)};
        }
        result = state->devices->SetFlags(
            D3D12_DEVICE_FACTORY_FLAG_DISALLOW_STORING_NEW_DEVICE_AS_SINGLETON);
        if (FAILED(result))
        {
            return RhiError{"ID3D12DeviceFactory::SetFlags", "separate devices",
                            d3d12::Code(result)};
        }
        if (auto error = AddRuntimeDetails(state->details))
        {
            return std::move(*error);
        }
        if (auto error = state->diagnostics.Start(*state->devices.Get()))
        {
            return std::move(*error);
        }
        result =
            CreateDXGIFactory2(state->diagnostics.FactoryFlags(), IID_PPV_ARGS(&state->factory));
        if (FAILED(result))
        {
            return RhiError{"CreateDXGIFactory2", "adapter enumeration", d3d12::Code(result)};
        }
        return state;
    }

    std::variant<std::vector<AdapterCandidate>, RhiError>
    d3d12::Instance::Enumerate(const detail::SurfaceBackend* surface)
    {
        return EnumerateAdapters(surface, nullptr);
    }

    std::variant<std::vector<AdapterCandidate>, RhiError>
    d3d12::Instance::EnumerateBindless(const detail::SurfaceBackend* surface,
                                       const BindlessDesc& request)
    {
        return EnumerateAdapters(surface, &request);
    }

    std::variant<std::vector<AdapterCandidate>, RhiError>
    d3d12::Instance::EnumerateAdapters(const detail::SurfaceBackend* surface,
                                       const BindlessDesc* request)
    {
        const auto factoryFlags = diagnostics.FactoryFlags();
        auto enumerated = d3d12::EnumerateDxgiAdapters(factory, factoryFlags);
        if (auto* error = std::get_if<RhiError>(&enumerated))
        {
            return std::move(*error);
        }
        auto& fresh = std::get<std::vector<d3d12::Adapter>>(enumerated);
        std::vector<AdapterCandidate> candidates;
        candidates.reserve(fresh.size());
        for (auto& adapter : fresh)
        {
            std::vector<std::string> reasons;
            if (adapter.software)
            {
                reasons.emplace_back("software adapter");
            }
            else if (auto error = d3d12::ProbeAdapter(*devices.Get(), adapter, surface != nullptr,
                                                      reasons, factoryFlags != 0, request))
            {
                return std::move(*error);
            }
            candidates.push_back({{}, adapter.info, std::move(reasons)});
        }
        adapters = std::move(fresh);
        return candidates;
    }

    std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
    d3d12::Instance::CreateDevice(uint32_t index, const detail::SurfaceBackend* surface)
    {
        return CreateDevice(index, surface, nullptr);
    }

    std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
    d3d12::Instance::CreateBindlessDevice(uint32_t index, const detail::SurfaceBackend* surface,
                                          const BindlessDesc& request)
    {
        return CreateDevice(index, surface, &request);
    }

    std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
    d3d12::Instance::CreateDevice(uint32_t index, const detail::SurfaceBackend* surface,
                                  const BindlessDesc* request)
    {
        const auto& adapter = adapters[index];
        if (adapter.software)
        {
            return AdapterRejection{{"software adapter"}};
        }
        auto state = std::make_unique<Device>(*this);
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
        if (request)
        {
            AdapterRejection rejection;
            if (auto error = CheckBindless(*state->device.Get(), *request, rejection.reasons))
            {
                return std::move(*error);
            }
            if (!rejection.reasons.empty())
            {
                return rejection;
            }
        }
        if (surface)
        {
            D3D12_FEATURE_DATA_FORMAT_SUPPORT format{DXGI_FORMAT_R8G8B8A8_UNORM};
            result = state->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &format,
                                                        sizeof(format));
            if (FAILED(result))
            {
                return state->Error("ID3D12Device::CheckFeatureSupport", "RGBA8_UNORM support",
                                    result);
            }
            if ((format.Support1 & kPresentationColorSupport) != kPresentationColorSupport)
            {
                return AdapterRejection{{"RGBA8_UNORM presentation unavailable"}};
            }
        }
        if (auto error = state->InitializeAllocator(*adapter.adapter.Get()))
        {
            return std::move(*error);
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
        std::unique_ptr<Bindless> bindless;
        if (request)
        {
            bindless = std::make_unique<Bindless>(*state, *request);
            if (auto error = bindless->Initialize())
            {
                return std::move(*error);
            }
        }
        return detail::CreatedDevice{std::move(state), adapter.info, std::move(bindless)};
    }

    std::variant<std::unique_ptr<detail::SurfaceBackend>, RhiError>
    d3d12::Instance::CreateSurface(Win32WindowHandle window)
    {
        if (!presentation)
        {
            return detail::UsageError("surface creation",
                                      "the instance was created without presentation");
        }
        const auto hwnd = static_cast<HWND>(window.hwnd);
        if (!IsWindow(hwnd))
        {
            return detail::UsageError("surface creation", "the HWND does not name a window");
        }
        return std::make_unique<Surface>(hwnd);
    }
}
