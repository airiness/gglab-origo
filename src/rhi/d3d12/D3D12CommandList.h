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
        void BeginRendering(detail::TextureBackend& texture, const TextureDesc& desc,
                            const ColorAttachmentOps& color, TextureSubresource target,
                            const std::optional<detail::DepthTarget>& depth) override;
        void EndRendering() override;
        void Dispatch(std::array<uint32_t, 3> groupCount) override;
        void Draw(const DrawArguments& arguments) override;
        void DrawMeshIndirect(detail::PipelineBackend& pipeline, detail::BufferBackend& buffer,
                              const DrawMeshIndirectArguments& arguments) override;
        void SetRasterArea(const Viewport& view, const Scissor& clip);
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
        bool rendering = false;
        bool descriptorHeapsSet = false;
        bool computeBindingsSet = false;
        bool graphicsBindingsSet = false;
    };
}
