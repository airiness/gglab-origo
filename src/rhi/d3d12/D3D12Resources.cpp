#include "D3D12Resources.h"

#include "D3D12Device.h"

namespace origo::rhi::d3d12
{
    namespace
    {
        D3D12_HEAP_PROPERTIES Heap(D3D12_HEAP_TYPE type)
        {
            return {.Type = type, .CreationNodeMask = 1, .VisibleNodeMask = 1};
        }

        struct OwnedTexture final : Texture
        {
            explicit OwnedTexture(Device& owner) : owner(owner) {}
            ~OwnedTexture() override
            {
                if (owner.retainNative)
                {
                    static_cast<void>(heap.Detach());
                    static_cast<void>(allocation.Detach());
                }
            }

            Device& owner;
            ComPtr<ID3D12Resource> allocation;
            ComPtr<ID3D12DescriptorHeap> heap;
        };
    }

    Buffer::~Buffer()
    {
        if (owner.retainNative)
        {
            static_cast<void>(resource.Detach());
        }
    }

    std::variant<std::span<const std::byte>, RhiError> Buffer::Map(uint64_t offset, size_t size)
    {
        const auto begin = static_cast<size_t>(offset);
        const D3D12_RANGE read{begin, begin + size};
        void* data = nullptr;
        const auto result = resource->Map(0, &read, &data);
        if (FAILED(result))
        {
            return owner.Error("ID3D12Resource::Map", "readback buffer", result);
        }
        return std::span(static_cast<const std::byte*>(data) + begin, size);
    }

    void Buffer::Unmap()
    {
        const D3D12_RANGE noWrites{};
        resource->Unmap(0, &noWrites);
    }

    std::variant<std::unique_ptr<detail::TextureBackend>, RhiError>
    Device::CreateTexture(const TextureDesc& desc)
    {
        auto target = std::make_unique<OwnedTexture>(*this);
        const auto heap = Heap(D3D12_HEAP_TYPE_DEFAULT);
        const D3D12_RESOURCE_DESC1 native{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                          .Width = desc.width,
                                          .Height = desc.height,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                          .SampleDesc = {1, 0},
                                          .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
        auto result = device->CreateCommittedResource3(
            &heap, D3D12_HEAP_FLAG_NONE, &native, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr,
            0, nullptr, IID_PPV_ARGS(&target->allocation));
        if (FAILED(result))
        {
            return Error("ID3D12Device10::CreateCommittedResource3", "offscreen color texture",
                         result);
        }
        const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                                             .NumDescriptors = 1};
        result = device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&target->heap));
        if (FAILED(result))
        {
            return Error("ID3D12Device::CreateDescriptorHeap", "offscreen RTV", result);
        }
        target->resource = target->allocation.Get();
        target->rtv = target->heap->GetCPUDescriptorHandleForHeapStart();
        device->CreateRenderTargetView(target->resource, nullptr, target->rtv);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        device->GetCopyableFootprints1(&native, 0, 1, 0, &footprint, nullptr, nullptr, nullptr);
        target->footprint = footprint.Footprint;
        return target;
    }

    std::variant<std::unique_ptr<detail::BufferBackend>, RhiError>
    Device::CreateReadbackBuffer(uint64_t size)
    {
        auto readback = std::make_unique<Buffer>(*this);
        const auto heap = Heap(D3D12_HEAP_TYPE_READBACK);
        const D3D12_RESOURCE_DESC1 desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                        .Width = size,
                                        .Height = 1,
                                        .DepthOrArraySize = 1,
                                        .MipLevels = 1,
                                        .SampleDesc = {1, 0},
                                        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        const auto result = device->CreateCommittedResource3(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr, 0,
            nullptr, IID_PPV_ARGS(&readback->resource));
        if (FAILED(result))
        {
            return Error("ID3D12Device10::CreateCommittedResource3", "readback buffer", result);
        }
        return readback;
    }
}
