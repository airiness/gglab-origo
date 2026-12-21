#include "D3D12Resources.h"

#include "D3D12Device.h"

#include <origo/core/EnumFlags.h>

#include <D3D12MemAlloc.h>

#include <cstring>
#include <utility>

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

    DXGI_FORMAT ColorFormat(TextureFormat format)
    {
        switch (format)
        {
        case TextureFormat::Rgba8Unorm:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::Bgra8Unorm:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case TextureFormat::Rgba8Srgb:
            return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case TextureFormat::Bgra8Srgb:
            return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        case TextureFormat::D32Float:
            break;
        }
        return DXGI_FORMAT_UNKNOWN;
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

    std::variant<std::span<const std::byte>, RhiError> Buffer::Map(uint64_t offset, size_t size,
                                                                   RhiErrorKind& failureKind)
    {
        const auto begin = static_cast<size_t>(offset);
        const D3D12_RANGE read{begin, begin + size};
        void* data = nullptr;
        const auto result = resource->Map(0, &read, &data);
        if (FAILED(result))
        {
            return owner.ReadError("ID3D12Resource::Map", "readback buffer", result, failureKind);
        }
        return std::span(static_cast<const std::byte*>(data) + begin, size);
    }

    void Buffer::Unmap()
    {
        const D3D12_RANGE noWrites{};
        resource->Unmap(0, &noWrites);
    }

    std::optional<RhiError> Device::CheckDepthAttachmentSupport() const
    {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_D32_FLOAT};
        const auto result =
            device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support));
        if (FAILED(result))
        {
            return Error("ID3D12Device::CheckFeatureSupport", "D32 depth attachment", result);
        }
        constexpr auto required =
            D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL;
        if ((support.Support1 & required) != required)
        {
            return detail::UsageError("query depth attachment support",
                                      "D32 depth attachments are unsupported");
        }
        return {};
    }

    std::variant<std::unique_ptr<detail::TextureBackend>, RhiError>
    Device::CreateTexture(const TextureDesc& desc)
    {
        if (desc.layerCount > D3D12_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION)
        {
            return detail::UsageError("create texture", "texture exceeds the device array limit");
        }
        auto target = std::make_unique<OwnedTexture>(*this);
        target->mipCount = desc.mipCount;
        const bool depth = desc.format == TextureFormat::D32Float;
        const bool colorAttachment = core::HasAnyFlags(desc.usage, TextureUsage::ColorAttachment);
        if (depth)
        {
            const auto extent = MaxColorExtent();
            if (desc.width > extent.width || desc.height > extent.height)
            {
                return detail::UsageError("create texture",
                                          "depth texture exceeds the device extent");
            }
            if (auto error = CheckDepthAttachmentSupport())
            {
                return std::move(*error);
            }
        }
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
        auto flags =
            colorAttachment ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE;
        if (depth)
        {
            flags =
                D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
        }
        const D3D12_RESOURCE_DESC1 native{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                          .Width = desc.width,
                                          .Height = desc.height,
                                          .DepthOrArraySize = static_cast<UINT16>(desc.layerCount),
                                          .MipLevels = static_cast<UINT16>(desc.mipCount),
                                          .Format = depth ? DXGI_FORMAT_D32_FLOAT
                                                          : DXGI_FORMAT_R8G8B8A8_UNORM,
                                          .SampleDesc = {1, 0},
                                          .Flags = flags};
        const D3D12_CLEAR_VALUE depthClear{.Format = DXGI_FORMAT_D32_FLOAT,
                                           .DepthStencil = {kReverseZClearDepth, 0}};
        auto result = allocator->CreateResource3(
            &allocation, &native, D3D12_BARRIER_LAYOUT_UNDEFINED, depth ? &depthClear : nullptr, 0,
            nullptr, &target->allocation, IID_PPV_ARGS(&target->ownedResource));
        if (FAILED(result))
        {
            const char* name =
                desc.debugName.empty() ? "offscreen texture" : desc.debugName.c_str();
            return Error("D3D12MA::Allocator::CreateResource3", name, result);
        }
        target->resource = target->ownedResource.Get();
        if (colorAttachment || depth)
        {
            const D3D12_DESCRIPTOR_HEAP_DESC viewHeap{
                .Type = depth ? D3D12_DESCRIPTOR_HEAP_TYPE_DSV : D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                .NumDescriptors = desc.mipCount * desc.layerCount};
            result = device->CreateDescriptorHeap(&viewHeap, IID_PPV_ARGS(&target->heap));
            if (FAILED(result))
            {
                const char* name = desc.debugName.empty()
                                       ? (depth ? "offscreen DSV" : "offscreen RTV")
                                       : desc.debugName.c_str();
                return Error("ID3D12Device::CreateDescriptorHeap", name, result);
            }
            const auto view = target->heap->GetCPUDescriptorHandleForHeapStart();
            target->attachmentIncrement = device->GetDescriptorHandleIncrementSize(viewHeap.Type);
            if (depth)
            {
                target->dsv = view;
            }
            else
            {
                target->rtv = view;
            }
            const bool array = desc.layerCount > 1;
            detail::ForEachSubresource(
                {0, desc.mipCount, 0, desc.layerCount},
                [&](TextureSubresource subresource)
                {
                    const auto handle = target->AttachmentView(view, subresource);
                    if (depth)
                    {
                        D3D12_DEPTH_STENCIL_VIEW_DESC dsv{.Format = native.Format};
                        if (array)
                        {
                            dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
                            dsv.Texture2DArray = {subresource.mip, subresource.layer, 1};
                        }
                        else
                        {
                            dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
                            dsv.Texture2D = {subresource.mip};
                        }
                        device->CreateDepthStencilView(target->resource, &dsv, handle);
                    }
                    else
                    {
                        D3D12_RENDER_TARGET_VIEW_DESC rtv{.Format = native.Format};
                        if (array)
                        {
                            rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
                            rtv.Texture2DArray = {subresource.mip, subresource.layer, 1, 0};
                        }
                        else
                        {
                            rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
                            rtv.Texture2D = {subresource.mip, 0};
                        }
                        device->CreateRenderTargetView(target->resource, &rtv, handle);
                    }
                });
        }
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
