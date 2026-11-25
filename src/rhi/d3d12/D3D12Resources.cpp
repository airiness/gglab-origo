#include "D3D12Resources.h"

#include "D3D12Device.h"

#include <D3D12MemAlloc.h>

namespace origo::rhi::d3d12
{
    namespace
    {
        struct OwnedTexture final : Texture
        {
            explicit OwnedTexture(Device& owner) : owner(owner) {}
            ~OwnedTexture() override
            {
                if (owner.retainNative)
                {
                    static_cast<void>(heap.Detach());
                    static_cast<void>(ownedResource.Detach());
                    static_cast<void>(allocation.Detach());
                }
            }

            Device& owner;
            ComPtr<D3D12MA::Allocation> allocation;
            ComPtr<ID3D12Resource> ownedResource;
            ComPtr<ID3D12DescriptorHeap> heap;
        };
    }

    Buffer::Buffer(Device& owner) : owner(owner)
    {
    }

    Buffer::~Buffer()
    {
        if (owner.retainNative)
        {
            static_cast<void>(resource.Detach());
            static_cast<void>(allocation.Detach());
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
        const D3D12MA::ALLOCATION_DESC allocation{.HeapType = D3D12_HEAP_TYPE_DEFAULT};
        const D3D12_RESOURCE_DESC1 native{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                          .Width = desc.width,
                                          .Height = desc.height,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                          .SampleDesc = {1, 0},
                                          .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
        auto result = allocator->CreateResource3(
            &allocation, &native, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, 0, nullptr,
            &target->allocation, IID_PPV_ARGS(&target->ownedResource));
        if (FAILED(result))
        {
            return Error("D3D12MA::Allocator::CreateResource3", "offscreen color texture", result);
        }
        const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                                             .NumDescriptors = 1};
        result = device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&target->heap));
        if (FAILED(result))
        {
            return Error("ID3D12Device::CreateDescriptorHeap", "offscreen RTV", result);
        }
        target->resource = target->ownedResource.Get();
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
        const D3D12MA::ALLOCATION_DESC allocation{.HeapType = D3D12_HEAP_TYPE_READBACK};
        const D3D12_RESOURCE_DESC1 desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                        .Width = size,
                                        .Height = 1,
                                        .DepthOrArraySize = 1,
                                        .MipLevels = 1,
                                        .SampleDesc = {1, 0},
                                        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        const auto result = allocator->CreateResource3(
            &allocation, &desc, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, 0, nullptr,
            &readback->allocation, IID_PPV_ARGS(&readback->resource));
        if (FAILED(result))
        {
            return Error("D3D12MA::Allocator::CreateResource3", "readback buffer", result);
        }
        return readback;
    }
}
