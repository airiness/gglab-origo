#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <dxgidebug.h>
#include <wrl/client.h>

#include <array>
#include <bit>
#include <format>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
    using Microsoft::WRL::ComPtr;

    void Check(HRESULT result, const char* operation)
    {
        if (FAILED(result))
        {
            throw std::runtime_error(
                std::format("{}: HRESULT 0x{:08X}", operation, static_cast<uint32_t>(result)));
        }
    }

    void CheckFormat(ID3D12Device& device)
    {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_R8G8B8A8_UNORM};
        Check(device.CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)),
              "CheckFeatureSupport RGBA8");
        constexpr auto required = D3D12_FORMAT_SUPPORT1_TEXTURE2D |
                                  D3D12_FORMAT_SUPPORT1_RENDER_TARGET |
                                  D3D12_FORMAT_SUPPORT1_DISPLAY;
        if ((support.Support1 & required) != required)
        {
            throw std::runtime_error("RGBA8 color attachment or display format unavailable");
        }
    }

    void Probe(IDXGIAdapter1& adapter)
    {
        ComPtr<ID3D12Device> device;
        Check(D3D12CreateDevice(&adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)),
              "D3D12CreateDevice");
        ComPtr<ID3D12InfoQueue> messages;
        Check(device.As(&messages), "ID3D12InfoQueue");
        D3D12_FEATURE_DATA_D3D12_OPTIONS12 options{};
        Check(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options, sizeof(options)),
              "CheckFeatureSupport OPTIONS12");
        if (!options.EnhancedBarriersSupported)
        {
            throw std::runtime_error("Enhanced Barriers unavailable");
        }
        CheckFormat(*device.Get());
        ComPtr<ID3D12CommandQueue> queue;
        D3D12_COMMAND_QUEUE_DESC queueDesc{};
        Check(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");
        ComPtr<ID3D12CommandAllocator> allocator;
        Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                             IID_PPV_ARGS(&allocator)),
              "CreateCommandAllocator");
        ComPtr<ID3D12GraphicsCommandList7> commands;
        Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                        IID_PPV_ARGS(&commands)),
              "CreateCommandList ID3D12GraphicsCommandList7");
        Check(commands->Close(), "Close command list");
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        heap.CreationNodeMask = 1;
        heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> readback;
        Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                              D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                              IID_PPV_ARGS(&readback)),
              "CreateCommittedResource READBACK");
        void* mapped = nullptr;
        const D3D12_RANGE noRead{};
        Check(readback->Map(0, &noRead, &mapped), "Map READBACK");
        readback->Unmap(0, &noRead);
        readback.Reset();
        commands.Reset();
        allocator.Reset();
        queue.Reset();
        for (UINT64 index = 0; index < messages->GetNumStoredMessages(); ++index)
        {
            SIZE_T size = 0;
            Check(messages->GetMessage(index, nullptr, &size), "GetMessage size");
            std::vector<std::byte> storage(size);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            Check(messages->GetMessage(index, message, &size), "GetMessage");
            if (message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
            {
                throw std::runtime_error(message->pDescription);
            }
        }
    }

    void PrintRuntime()
    {
        const HMODULE runtime = GetModuleHandleW(L"D3D12Core.dll");
        wchar_t path[32768]{};
        const auto length = GetModuleFileNameW(runtime, path, static_cast<DWORD>(std::size(path)));
        if (!runtime || !length || length == std::size(path))
        {
            throw std::runtime_error("D3D12Core module path unavailable");
        }
        const auto sdkVersion = GetProcAddress(runtime, "D3D12SDKVersion");
        DWORD unused = 0;
        const DWORD size = GetFileVersionInfoSizeW(path, &unused);
        std::vector<std::byte> version(size);
        void* fixedInfo = nullptr;
        UINT infoSize = 0;
        if (!size || !GetFileVersionInfoW(path, 0, size, version.data()) ||
            !VerQueryValueW(version.data(), L"\\", &fixedInfo, &infoSize) ||
            infoSize < sizeof(VS_FIXEDFILEINFO))
        {
            throw std::runtime_error("D3D12Core module file version unavailable");
        }
        const auto& info = *static_cast<const VS_FIXEDFILEINFO*>(fixedInfo);
        std::wcout << L"Loaded D3D12Core: " << path << L" (" << HIWORD(info.dwFileVersionMS) << L'.'
                   << LOWORD(info.dwFileVersionMS) << L'.' << HIWORD(info.dwFileVersionLS) << L'.'
                   << LOWORD(info.dwFileVersionLS) << L")\n";
        if (sdkVersion)
        {
            std::cout << "Loaded D3D12SDKVersion: " << *std::bit_cast<const UINT*>(sdkVersion)
                      << '\n';
        }
    }

    void CheckDxgiMessages(IDXGIInfoQueue& messages)
    {
        for (UINT64 index = 0; index < messages.GetNumStoredMessages(DXGI_DEBUG_ALL); ++index)
        {
            SIZE_T size = 0;
            Check(messages.GetMessage(DXGI_DEBUG_ALL, index, nullptr, &size),
                  "DXGI GetMessage size");
            std::vector<std::byte> storage(size);
            auto* message = reinterpret_cast<DXGI_INFO_QUEUE_MESSAGE*>(storage.data());
            Check(messages.GetMessage(DXGI_DEBUG_ALL, index, message, &size), "DXGI GetMessage");
            if (message->Severity <= DXGI_INFO_QUEUE_MESSAGE_SEVERITY_WARNING)
            {
                throw std::runtime_error(message->pDescription);
            }
        }
    }
}

int main()
{
    try
    {
        std::cout << "Agility SDK package: " << ORIGO_AGILITY_PACKAGE_VERSION
                  << "\nRequested D3D12SDKVersion: " << D3D12_SDK_VERSION << std::endl;
        ComPtr<ID3D12Debug> debug;
        Check(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)), "D3D12GetDebugInterface");
        debug->EnableDebugLayer();
        ComPtr<IDXGIInfoQueue> dxgiMessages;
        Check(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&dxgiMessages)), "IDXGIInfoQueue");
        ComPtr<IDXGIFactory4> factory;
        Check(CreateDXGIFactory2(DXGI_CREATE_FACTORY_DEBUG, IID_PPV_ARGS(&factory)),
              "CreateDXGIFactory2");
        bool supported = true;
        unsigned probed = 0;
        for (UINT index = 0;; ++index)
        {
            ComPtr<IDXGIAdapter1> adapter;
            const auto result = factory->EnumAdapters1(index, &adapter);
            if (result == DXGI_ERROR_NOT_FOUND)
            {
                break;
            }
            Check(result, "EnumAdapters1");
            DXGI_ADAPTER_DESC1 desc{};
            Check(adapter->GetDesc1(&desc), "GetDesc1");
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            {
                continue;
            }
            ++probed;
            std::wcout << L"Adapter: " << desc.Description << std::endl;
            std::cout << "LUID: ";
            for (auto byte :
                 std::bit_cast<std::array<unsigned char, sizeof(LUID)>>(desc.AdapterLuid))
            {
                std::cout << std::format("{:02x}", byte);
            }
            std::cout << '\n';
            try
            {
                Probe(*adapter.Get());
                std::cout
                    << "Enhanced Barriers, direct queue, RGBA8 readback, Debug Layer: passed\n";
            }
            catch (const std::exception& error)
            {
                std::cerr << error.what() << '\n';
                supported = false;
            }
        }
        factory.Reset();
        CheckDxgiMessages(*dxgiMessages.Get());
        PrintRuntime();
        return supported && probed ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
