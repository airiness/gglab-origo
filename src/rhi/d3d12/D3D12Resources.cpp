#include "D3D12Resources.h"

#include "D3D12Device.h"

#include <origo/core/EnumFlags.h>

#include <D3D12MemAlloc.h>

#include <cstring>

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

    Buffer::Buffer(Device& owner, MemoryUsage memoryUsage) : owner(owner), memoryUsage(memoryUsage)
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

    std::optional<RhiError> Buffer::Write(uint64_t offset, std::span<const std::byte> bytes)
    {
        const D3D12_RANGE noReads{};
        void* data = nullptr;
        const auto result = resource->Map(0, &noReads, &data);
        if (FAILED(result))
        {
            return owner.Error("ID3D12Resource::Map", "upload buffer", result);
        }
        const auto begin = static_cast<size_t>(offset);
        std::memcpy(static_cast<std::byte*>(data) + begin, bytes.data(), bytes.size());
        const D3D12_RANGE written{begin, begin + bytes.size()};
        resource->Unmap(0, &written);
        return {};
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
        const bool colorAttachment = core::HasAnyFlags(desc.usage, TextureUsage::ColorAttachment);
        if (core::HasAnyFlags(desc.usage, TextureUsage::Sampled))
        {
            D3D12_FEATURE_DATA_FORMAT_SUPPORT format{DXGI_FORMAT_R8G8B8A8_UNORM};
            const auto checked =
                device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &format, sizeof(format));
            if (FAILED(checked))
            {
                return Error("ID3D12Device::CheckFeatureSupport", "sampled texture", checked);
            }
            auto required = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
            if (colorAttachment)
            {
                required |= D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
            }
            if ((format.Support1 & required) != required)
            {
                return detail::UsageError(
                    "create texture",
                    "RGBA8 does not support the requested sampled texture usages");
            }
        }
        const D3D12MA::ALLOCATION_DESC allocation{.HeapType = D3D12_HEAP_TYPE_DEFAULT};
        const D3D12_RESOURCE_DESC1 native{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                          .Width = desc.width,
                                          .Height = desc.height,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                          .SampleDesc = {1, 0},
                                          .Flags = colorAttachment
                                                       ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET
                                                       : D3D12_RESOURCE_FLAG_NONE};
        auto result = allocator->CreateResource3(
            &allocation, &native, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, 0, nullptr,
            &target->allocation, IID_PPV_ARGS(&target->ownedResource));
        if (FAILED(result))
        {
            const char* name =
                desc.debugName.empty() ? "offscreen texture" : desc.debugName.c_str();
            return Error("D3D12MA::Allocator::CreateResource3", name, result);
        }
        target->resource = target->ownedResource.Get();
        if (colorAttachment)
        {
            const D3D12_DESCRIPTOR_HEAP_DESC rtv{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                                                 .NumDescriptors = 1};
            result = device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&target->heap));
            if (FAILED(result))
            {
                const char* name =
                    desc.debugName.empty() ? "offscreen RTV" : desc.debugName.c_str();
                return Error("ID3D12Device::CreateDescriptorHeap", name, result);
            }
            target->rtv = target->heap->GetCPUDescriptorHandleForHeapStart();
            device->CreateRenderTargetView(target->resource, nullptr, target->rtv);
        }
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        device->GetCopyableFootprints1(&native, 0, 1, 0, &footprint, nullptr, nullptr, nullptr);
        target->footprint = footprint.Footprint;
        return target;
    }

    std::variant<std::unique_ptr<detail::BufferBackend>, RhiError>
    Device::CreateBuffer(const BufferDesc& desc)
    {
        D3D12MA::ALLOCATION_DESC allocation{};
        switch (desc.memoryUsage)
        {
        case MemoryUsage::GpuOnly:
            allocation.HeapType = D3D12_HEAP_TYPE_DEFAULT;
            break;
        case MemoryUsage::Upload:
        case MemoryUsage::Dynamic:
            allocation.HeapType = D3D12_HEAP_TYPE_UPLOAD;
            break;
        case MemoryUsage::Readback:
            allocation.HeapType = D3D12_HEAP_TYPE_READBACK;
            break;
        default:
            return detail::UsageError("create buffer", "unsupported buffer memory usage");
        }
        auto buffer = std::make_unique<Buffer>(*this, desc.memoryUsage);
        const D3D12_RESOURCE_DESC1 native{
            .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
            .Width = desc.sizeBytes,
            .Height = 1,
            .DepthOrArraySize = 1,
            .MipLevels = 1,
            .SampleDesc = {1, 0},
            .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
            .Flags = core::HasAnyFlags(desc.usage, BufferUsage::ShaderReadWrite)
                         ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
                         : D3D12_RESOURCE_FLAG_NONE};
        const auto result = allocator->CreateResource3(
            &allocation, &native, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, 0, nullptr,
            &buffer->allocation, IID_PPV_ARGS(&buffer->resource));
        if (FAILED(result))
        {
            const char* name = desc.debugName.empty() ? "buffer" : desc.debugName.c_str();
            return Error("D3D12MA::Allocator::CreateResource3", name, result);
        }
        return buffer;
    }
}
