#include "BindlessAbiProbe.h"

#include <bit>
#include <cstring>
#include <format>
#include <iostream>
#include <string>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <dxgidebug.h>
#include <wrl/client.h>

namespace origo::rhi::test
{
    namespace
    {
        using Microsoft::WRL::ComPtr;

        void Check(HRESULT result, std::string_view operation)
        {
            if (FAILED(result))
            {
                throw std::runtime_error(
                    std::format("{}: HRESULT {:#010x}", operation, static_cast<uint32_t>(result)));
            }
        }

        template <typename Message, typename Severity, typename Reader>
        void CheckMessages(std::string_view scope, UINT64 count, UINT64 discarded, Severity warning,
                           Reader read)
        {
            bool failed = discarded != 0;
            for (UINT64 index = 0; index < count; ++index)
            {
                SIZE_T size = 0;
                Check(read(index, nullptr, &size), "GetMessage size");
                std::vector<std::byte> storage(size);
                auto* message = reinterpret_cast<Message*>(storage.data());
                Check(read(index, message, &size), "GetMessage");
                if (message->Severity <= warning)
                {
                    std::cerr << scope << " validation " << message->ID << ' '
                              << message->pDescription << '\n';
                    failed = true;
                }
            }
            std::cout << scope << " InfoQueue checked " << count << " messages, discarded "
                      << discarded << '\n';
            if (failed)
            {
                throw std::runtime_error(std::string(scope) +
                                         " validation reported a warning or error");
            }
        }

        void ReportRuntime()
        {
            const auto core = GetModuleHandleW(L"D3D12Core.dll");
            const auto sdk = core ? GetProcAddress(core, "D3D12SDKVersion") : nullptr;
            if (!sdk)
            {
                throw std::runtime_error("Could not identify the loaded D3D12Core runtime");
            }
            std::cout << "Agility package " << ORIGO_AGILITY_PACKAGE_VERSION << ", loaded SDK "
                      << *std::bit_cast<const UINT*>(sdk) << '\n';
        }

        bool SupportsBindless(ID3D12Device& device, Capacity capacity)
        {
            D3D12_FEATURE_DATA_SHADER_MODEL shader{D3D_SHADER_MODEL_6_6};
            D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
            D3D12_FEATURE_DATA_ROOT_SIGNATURE root{D3D_ROOT_SIGNATURE_VERSION_1_1};
            D3D12_FEATURE_DATA_D3D12_OPTIONS12 barriers{};
            D3D12_FEATURE_DATA_FORMAT_SUPPORT format{DXGI_FORMAT_R8G8B8A8_UNORM};
            Check(device.CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shader, sizeof(shader)),
                  "CheckFeatureSupport shader model");
            Check(
                device.CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)),
                "CheckFeatureSupport binding tier");
            Check(device.CheckFeatureSupport(D3D12_FEATURE_ROOT_SIGNATURE, &root, sizeof(root)),
                  "CheckFeatureSupport root signature");
            Check(device.CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &barriers,
                                             sizeof(barriers)),
                  "CheckFeatureSupport Enhanced Barriers");
            Check(device.CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &format, sizeof(format)),
                  "CheckFeatureSupport RGBA8");
            const bool sampling = (format.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) != 0;
            std::cout << std::format("SM {:#x}, binding tier {}, root signature {:#x}, Enhanced "
                                     "Barriers {}, RGBA8 sampling {}\n",
                                     static_cast<unsigned>(shader.HighestShaderModel),
                                     static_cast<unsigned>(options.ResourceBindingTier),
                                     static_cast<unsigned>(root.HighestVersion),
                                     barriers.EnhancedBarriersSupported != 0, sampling);
            return shader.HighestShaderModel >= D3D_SHADER_MODEL_6_6 &&
                   options.ResourceBindingTier == D3D12_RESOURCE_BINDING_TIER_3 &&
                   root.HighestVersion >= D3D_ROOT_SIGNATURE_VERSION_1_1 &&
                   barriers.EnhancedBarriersSupported && sampling &&
                   capacity.resources <= D3D12_MAX_SHADER_VISIBLE_DESCRIPTOR_HEAP_SIZE_TIER_2 &&
                   capacity.samplers <= D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE;
        }

        ComPtr<ID3D12Resource> MakeResource(ID3D12Device& device, D3D12_HEAP_TYPE heapType,
                                            const D3D12_RESOURCE_DESC& desc,
                                            D3D12_RESOURCE_STATES state)
        {
            const D3D12_HEAP_PROPERTIES heap{
                .Type = heapType, .CreationNodeMask = 1, .VisibleNodeMask = 1};
            ComPtr<ID3D12Resource> resource;
            Check(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                                 IID_PPV_ARGS(&resource)),
                  "CreateCommittedResource");
            return resource;
        }

        ComPtr<ID3D12Resource> MakeBuffer(ID3D12Device& device, uint64_t size, D3D12_HEAP_TYPE heap,
                                          D3D12_RESOURCE_STATES state,
                                          D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
        {
            const D3D12_RESOURCE_DESC desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                           .Width = size,
                                           .Height = 1,
                                           .DepthOrArraySize = 1,
                                           .MipLevels = 1,
                                           .SampleDesc = {1, 0},
                                           .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                                           .Flags = flags};
            return MakeResource(device, heap, desc, state);
        }

        ComPtr<ID3D12DescriptorHeap> MakeHeap(ID3D12Device& device, D3D12_DESCRIPTOR_HEAP_TYPE type,
                                              uint32_t count)
        {
            const D3D12_DESCRIPTOR_HEAP_DESC desc{type, count,
                                                  D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
            ComPtr<ID3D12DescriptorHeap> heap;
            Check(device.CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)), "CreateDescriptorHeap");
            return heap;
        }

        D3D12_CPU_DESCRIPTOR_HANDLE At(ID3D12Device& device, ID3D12DescriptorHeap& heap,
                                       uint32_t slot)
        {
            auto handle = heap.GetCPUDescriptorHandleForHeapStart();
            handle.ptr += static_cast<SIZE_T>(slot) *
                          device.GetDescriptorHandleIncrementSize(heap.GetDesc().Type);
            return handle;
        }

        ComPtr<ID3D12RootSignature> MakeRootSignature(ID3D12Device& device)
        {
            std::array<D3D12_ROOT_PARAMETER1, 2> parameters{};
            parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            parameters[0].Descriptor = {0, 1, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
            parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            parameters[1].Constants = {1, 1, kPushSize / sizeof(uint32_t)};
            parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = {static_cast<UINT>(parameters.size()), parameters.data(), 0, nullptr,
                             D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                                 D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED};
            ComPtr<ID3DBlob> serialized;
            ComPtr<ID3DBlob> errors;
            const auto result = D3D12SerializeVersionedRootSignature(&desc, &serialized, &errors);
            if (FAILED(result) && errors)
            {
                std::cerr << static_cast<const char*>(errors->GetBufferPointer()) << '\n';
            }
            Check(result, "D3D12SerializeVersionedRootSignature");
            ComPtr<ID3D12RootSignature> root;
            Check(device.CreateRootSignature(0, serialized->GetBufferPointer(),
                                             serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
                  "CreateRootSignature");
            return root;
        }

        void Transition(ID3D12GraphicsCommandList& list, ID3D12Resource& resource,
                        D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
        {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition = {&resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before,
                                  after};
            list.ResourceBarrier(1, &barrier);
        }

        std::vector<std::byte> Dispatch(ID3D12Device& device, std::span<const uint32_t> shader,
                                        const Fixture& fixture, Capacity capacity)
        {
            auto resources =
                MakeHeap(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, capacity.resources);
            auto samplers = MakeHeap(device, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, capacity.samplers);
            std::cout << "Resource capacity " << capacity.resources << "/"
                      << resources->GetDesc().NumDescriptors << ", sampler capacity "
                      << capacity.samplers << "/" << samplers->GetDesc().NumDescriptors << '\n';
            const auto root = MakeRootSignature(device);
            const D3D12_COMPUTE_PIPELINE_STATE_DESC pipelineDesc{
                .pRootSignature = root.Get(), .CS = {shader.data(), shader.size_bytes()}};
            ComPtr<ID3D12PipelineState> pipeline;
            Check(device.CreateComputePipelineState(&pipelineDesc, IID_PPV_ARGS(&pipeline)),
                  "CreateComputePipelineState");

            const auto upload = MakeBuffer(device, kUploadSize, D3D12_HEAP_TYPE_UPLOAD,
                                           D3D12_RESOURCE_STATE_GENERIC_READ);
            const auto output =
                MakeBuffer(device, kOutputSize, D3D12_HEAP_TYPE_DEFAULT,
                           D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            const auto readback = MakeBuffer(device, kOutputSize, D3D12_HEAP_TYPE_READBACK,
                                             D3D12_RESOURCE_STATE_COPY_DEST);
            const D3D12_RANGE empty{0, 0};
            void* mapped = nullptr;
            Check(upload->Map(0, &empty, &mapped), "Map upload buffer");
            std::memcpy(mapped, fixture.upload.data(), fixture.upload.size());
            const D3D12_RANGE written{0, fixture.upload.size()};
            upload->Unmap(0, &written);

            for (const auto views : kBufferViewGroups)
            {
                for (const auto& view : views)
                {
                    D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
                    desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
                    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                    const auto stride = view.stride ? view.stride : 4;
                    desc.Buffer.FirstElement = view.offset / stride;
                    desc.Buffer.NumElements = view.size / stride;
                    desc.Buffer.StructureByteStride = view.stride;
                    if (view.stride == 0)
                    {
                        desc.Format = DXGI_FORMAT_R32_TYPELESS;
                        desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
                    }
                    device.CreateShaderResourceView(upload.Get(), &desc,
                                                    At(device, *resources.Get(), view.slot));
                }
            }
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            uav.Buffer.FirstElement = kOutputOffset / sizeof(Record);
            uav.Buffer.NumElements = kLaneCount;
            uav.Buffer.StructureByteStride = sizeof(Record);
            device.CreateUnorderedAccessView(output.Get(), nullptr, &uav,
                                             At(device, *resources.Get(), kOutputSlot));

            const D3D12_RESOURCE_DESC textureDesc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                                  .Width = kTextureWidth,
                                                  .Height = 1,
                                                  .DepthOrArraySize = 1,
                                                  .MipLevels = 1,
                                                  .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                                  .SampleDesc = {1, 0}};
            std::array<ComPtr<ID3D12Resource>, 2> textures;
            for (uint32_t index = 0; index < textures.size(); ++index)
            {
                textures[index] = MakeResource(device, D3D12_HEAP_TYPE_DEFAULT, textureDesc,
                                               D3D12_RESOURCE_STATE_COPY_DEST);
                device.CreateShaderResourceView(
                    textures[index].Get(), nullptr,
                    At(device, *resources.Get(), kFirstTextureSlot + index));
                const D3D12_SAMPLER_DESC sampler{.Filter = index == 0
                                                               ? D3D12_FILTER_MIN_MAG_MIP_POINT
                                                               : D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                                                 .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                                 .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                                 .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                                 .MaxAnisotropy = 1,
                                                 .ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER};
                device.CreateSampler(&sampler, At(device, *samplers.Get(), 1 + index));
            }

            const D3D12_COMMAND_QUEUE_DESC queueDesc{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
            ComPtr<ID3D12CommandQueue> queue;
            ComPtr<ID3D12CommandAllocator> allocator;
            ComPtr<ID3D12GraphicsCommandList> list;
            ComPtr<ID3D12Fence> fence;
            Check(device.CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)),
                  "CreateCommandQueue");
            Check(device.CreateCommandAllocator(queueDesc.Type, IID_PPV_ARGS(&allocator)),
                  "CreateCommandAllocator");
            Check(device.CreateCommandList(0, queueDesc.Type, allocator.Get(), pipeline.Get(),
                                           IID_PPV_ARGS(&list)),
                  "CreateCommandList");
            Check(device.CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)),
                  "CreateFence");
            for (uint32_t index = 0; index < textures.size(); ++index)
            {
                D3D12_TEXTURE_COPY_LOCATION destination{textures[index].Get(),
                                                        D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
                D3D12_TEXTURE_COPY_LOCATION source{upload.Get(),
                                                   D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
                source.PlacedFootprint = {
                    kTextureOffset + index * kViewAlignment,
                    {textureDesc.Format, kTextureWidth, 1, 1, kTextureRowPitch}};
                list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
                Transition(*list.Get(), *textures[index].Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            Transition(*list.Get(), *output.Get(), D3D12_RESOURCE_STATE_COMMON,
                       D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyBufferRegion(output.Get(), 0, upload.Get(), kOutputInitializer, kOutputSize);
            Transition(*list.Get(), *output.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            ID3D12DescriptorHeap* heaps[]{resources.Get(), samplers.Get()};
            list->SetDescriptorHeaps(2, heaps);
            list->SetComputeRootSignature(root.Get());
            list->SetComputeRootConstantBufferView(0, upload->GetGPUVirtualAddress() + kPassOffset);
            list->SetComputeRoot32BitConstants(1, static_cast<UINT>(fixture.push.size()),
                                               fixture.push.data(), 0);
            list->Dispatch(1, 1, 1);
            Transition(*list.Get(), *output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_COPY_SOURCE);
            list->CopyBufferRegion(readback.Get(), 0, output.Get(), 0, kOutputSize);
            Check(list->Close(), "Close command list");
            ID3D12CommandList* lists[]{list.Get()};
            queue->ExecuteCommandLists(1, lists);
            Check(queue->Signal(fence.Get(), 1), "Signal readback fence");
            Check(fence->SetEventOnCompletion(1, nullptr), "Wait for readback fence");
            Check(device.GetDeviceRemovedReason(), "Readback device state");
            const D3D12_RANGE read{0, kOutputSize};
            std::vector<std::byte> bytes(kOutputSize);
            Check(readback->Map(0, &read, &mapped), "Map readback buffer");
            std::memcpy(bytes.data(), mapped, bytes.size());
            readback->Unmap(0, &empty);
            return bytes;
        }
    }

    std::vector<std::byte> RunBindlessProbe(std::span<const uint32_t> shader,
                                            const Fixture& fixture, Capacity capacity,
                                            std::string_view adapterFilter)
    {
        ComPtr<ID3D12DeviceFactory> devices;
        Check(D3D12GetInterface(CLSID_D3D12DeviceFactory, IID_PPV_ARGS(&devices)),
              "D3D12GetInterface");
        ReportRuntime();
        wchar_t setting[2]{};
        const bool validation =
            GetEnvironmentVariableW(L"ORIGO_D3D12_DEBUG_LAYER", setting, 2) == 1 &&
            setting[0] == L'1';
        ComPtr<IDXGIInfoQueue> dxgiMessages;
        if (validation)
        {
            ComPtr<ID3D12Debug> debug;
            Check(devices->GetConfigurationInterface(CLSID_D3D12Debug, IID_PPV_ARGS(&debug)),
                  "Get D3D12 Debug Layer");
            debug->EnableDebugLayer();
            Check(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&dxgiMessages)), "Get DXGI InfoQueue");
        }
        std::cout << "D3D12 Debug Layer " << (validation ? "enabled" : "disabled") << '\n';
        ComPtr<IDXGIFactory6> factory;
        Check(
            CreateDXGIFactory2(validation ? DXGI_CREATE_FACTORY_DEBUG : 0, IID_PPV_ARGS(&factory)),
            "CreateDXGIFactory2");
        for (UINT index = 0;; ++index)
        {
            ComPtr<IDXGIAdapter1> adapter;
            const auto found = factory->EnumAdapterByGpuPreference(
                index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
            if (found == DXGI_ERROR_NOT_FOUND)
            {
                break;
            }
            Check(found, "EnumAdapterByGpuPreference");
            DXGI_ADAPTER_DESC1 desc{};
            Check(adapter->GetDesc1(&desc), "GetDesc1");
            char name[512]{};
            if (!WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name), nullptr,
                                     nullptr))
            {
                throw std::runtime_error("Cannot convert DXGI adapter name");
            }
            if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
                std::string_view(name).find(adapterFilter) == std::string_view::npos)
            {
                continue;
            }
            std::cout << std::format("Adapter {} LUID {:08x}:{:08x}\n", name,
                                     static_cast<uint32_t>(desc.AdapterLuid.HighPart),
                                     desc.AdapterLuid.LowPart);
            LARGE_INTEGER version{};
            if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version)))
            {
                std::cout << std::format("Driver {}.{}.{}.{}\n", HIWORD(version.HighPart),
                                         LOWORD(version.HighPart), HIWORD(version.LowPart),
                                         LOWORD(version.LowPart));
            }
            ComPtr<ID3D12Device> device;
            const auto created =
                devices->CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device));
            if (created == DXGI_ERROR_UNSUPPORTED || created == E_NOINTERFACE)
            {
                std::cout << "Adapter lacks D3D feature level 12.0\n";
                continue;
            }
            Check(created, "Create D3D12 device");
            if (!SupportsBindless(*device.Get(), capacity))
            {
                continue;
            }
            ComPtr<ID3D12InfoQueue> messages;
            if (validation)
            {
                Check(device.As(&messages), "Get D3D12 InfoQueue");
            }
            auto bytes = Dispatch(*device.Get(), shader, fixture, capacity);
            if (validation)
            {
                CheckMessages<D3D12_MESSAGE>("D3D12", messages->GetNumStoredMessages(),
                                             messages->GetNumMessagesDiscardedByMessageCountLimit(),
                                             D3D12_MESSAGE_SEVERITY_WARNING,
                                             [&](UINT64 id, D3D12_MESSAGE* message, SIZE_T* size)
                                             { return messages->GetMessage(id, message, size); });
                messages.Reset();
                device.Reset();
                factory.Reset();
                CheckMessages<DXGI_INFO_QUEUE_MESSAGE>(
                    "DXGI", dxgiMessages->GetNumStoredMessages(DXGI_DEBUG_ALL),
                    dxgiMessages->GetNumMessagesDiscardedByMessageCountLimit(DXGI_DEBUG_ALL),
                    DXGI_INFO_QUEUE_MESSAGE_SEVERITY_WARNING,
                    [&](UINT64 id, DXGI_INFO_QUEUE_MESSAGE* message, SIZE_T* size)
                    { return dxgiMessages->GetMessage(DXGI_DEBUG_ALL, id, message, size); });
            }
            return bytes;
        }
        throw AdapterUnavailable("No matching D3D12 adapter satisfies the probe requirements");
    }
}
