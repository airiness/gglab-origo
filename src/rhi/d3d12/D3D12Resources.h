#pragma once

#include "Backend.h"
#include "D3D12Native.h"

namespace D3D12MA
{
    class Allocation;
}

namespace origo::rhi::d3d12
{
    struct Device;
    [[nodiscard]] DXGI_FORMAT ColorFormat(TextureFormat format);

    // Native recording payload. The allocation and descriptor live in the owning texture or
    // swapchain generation.
    struct Texture : detail::TextureBackend
    {
        ID3D12Resource* resource = nullptr;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
        D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
        uint32_t mipCount = 1;
        uint32_t attachmentIncrement = 0;

        [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE
        AttachmentView(D3D12_CPU_DESCRIPTOR_HANDLE base, TextureSubresource subresource) const
        {
            return {base.ptr +
                    SIZE_T{attachmentIncrement} * detail::SubresourceIndex(mipCount, subresource)};
        }
    };

    struct Buffer final : detail::BufferBackend
    {
        std::optional<RhiError> Write(uint64_t offset, std::span<const std::byte> bytes) override;
        Buffer(Device& owner, MemoryUsage memoryUsage);
        ~Buffer() override;

        std::variant<std::span<const std::byte>, RhiError> Map(uint64_t offset, size_t size,
                                                               RhiErrorKind& failureKind) override;
        void Unmap() override;

        Device& owner;
        MemoryUsage memoryUsage;
        ComPtr<D3D12MA::Allocation> allocation;
        ComPtr<ID3D12Resource> resource;
    };
}
