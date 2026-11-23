#include "D3D12Device.h"

namespace origo::rhi::d3d12
{
    namespace
    {
        D3D12_HEAP_PROPERTIES Heap(D3D12_HEAP_TYPE type)
        {
            return {.Type = type, .CreationNodeMask = 1, .VisibleNodeMask = 1};
        }
    }

    Texture::~Texture()
    {
        if (owner.retainNative)
        {
            static_cast<void>(rtv.Detach());
            static_cast<void>(resource.Detach());
        }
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
        auto target = std::make_unique<Texture>(*this);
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
            0, nullptr, IID_PPV_ARGS(&target->resource));
        if (FAILED(result))
        {
            return Error("ID3D12Device10::CreateCommittedResource3", "offscreen color texture",
                         result);
        }
        const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                                             .NumDescriptors = 1};
        result = device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&target->rtv));
        if (FAILED(result))
        {
            return Error("ID3D12Device::CreateDescriptorHeap", "offscreen RTV", result);
        }
        device->CreateRenderTargetView(target->resource.Get(), nullptr,
                                       target->rtv->GetCPUDescriptorHandleForHeapStart());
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
