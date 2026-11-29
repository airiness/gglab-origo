#pragma once

#include "Backend.h"
#include "D3D12Native.h"

namespace origo::rhi::d3d12
{
    struct Device;

    struct GraphicsCommands final : detail::CommandStorage
    {
        explicit GraphicsCommands(Device& owner) : owner(owner) {}
        ~GraphicsCommands() override;

        std::optional<RhiError> Reset() override;
        std::optional<RhiError> Begin() override;
        std::optional<RhiError> End() override;
        void Barrier(detail::TextureBackend& texture, const TextureTransition& transition,
                     TextureSubresourceRange range) override;
        void Barrier(detail::BufferBackend& buffer, AccessScope source,
                     AccessScope destination) override;
        void BeginClear(detail::TextureBackend& texture, const TextureDesc& desc,
                        const std::array<float, 4>& color, detail::TextureBackend* depth,
                        TextureSubresource target, TextureSubresource depthSubresource) override;
        void EndClear() override {}
        void Dispatch(std::array<uint32_t, 3> groupCount) override;
        void Draw(const DrawArguments& arguments) override;
        void Copy(detail::BufferBackend& source, detail::BufferBackend& destination,
                  BufferCopyRegion region) override;
        void Copy(detail::BufferBackend& buffer, detail::TextureBackend& texture,
                  const TextureDesc& desc, BufferImageLayout layout,
                  TextureSubresource subresource) override;
        void Copy(detail::TextureBackend& texture, const TextureDesc& desc,
                  detail::BufferBackend& buffer, BufferImageLayout layout,
                  TextureSubresource subresource) override;

        Device& owner;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList7> list;
        bool open = false;
        bool descriptorHeapsSet = false;
        bool computeBindingsSet = false;
        bool graphicsBindingsSet = false;
    };
}
