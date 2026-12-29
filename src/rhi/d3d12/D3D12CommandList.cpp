#include "D3D12CommandList.h"

#include "D3D12Device.h"
#include "D3D12Queue.h"
#include "D3D12Resources.h"

#include <algorithm>

namespace origo::rhi::d3d12
{
    void GraphicsCommands::Dispatch(std::array<uint32_t, 3> groupCount)
    {
        list->Dispatch(groupCount[0], groupCount[1], groupCount[2]);
    }

    void GraphicsCommands::SetRasterArea(const Viewport& view, const Scissor& clip)
    {
        const D3D12_VIEWPORT viewport{view.x, view.y, view.width, view.height, 0, 1};
        const D3D12_RECT scissor{static_cast<LONG>(clip.x), static_cast<LONG>(clip.y),
                                 static_cast<LONG>(clip.x + clip.width),
                                 static_cast<LONG>(clip.y + clip.height)};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
    }

    void GraphicsCommands::Draw(const DrawArguments& arguments)
    {
        SetRasterArea(arguments.viewport, arguments.scissor);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(arguments.vertexCount, arguments.instanceCount, arguments.firstVertex,
                            arguments.firstInstance);
    }

    namespace
    {
        D3D12_BARRIER_SYNC Sync(PipelineStage stage)
        {
            if (IsShaderReadStages(stage))
            {
                auto sync = D3D12_BARRIER_SYNC_NONE;
                if (core::HasAnyFlags(stage, PipelineStage::MeshShader))
                {
                    sync |= D3D12_BARRIER_SYNC_NON_PIXEL_SHADING;
                }
                if (core::HasAnyFlags(stage, PipelineStage::VertexShader))
                {
                    sync |= D3D12_BARRIER_SYNC_VERTEX_SHADING;
                }
                if (core::HasAnyFlags(stage, PipelineStage::FragmentShader))
                {
                    sync |= D3D12_BARRIER_SYNC_PIXEL_SHADING;
                }
                if (core::HasAnyFlags(stage, PipelineStage::ComputeShader))
                {
                    sync |= D3D12_BARRIER_SYNC_COMPUTE_SHADING;
                }
                return sync;
            }
            switch (stage)
            {
            case PipelineStage::ColorAttachmentOutput:
                return D3D12_BARRIER_SYNC_RENDER_TARGET;
            case PipelineStage::DepthTests:
                return D3D12_BARRIER_SYNC_DEPTH_STENCIL;
            case PipelineStage::DrawIndirect:
                return D3D12_BARRIER_SYNC_EXECUTE_INDIRECT;
            case PipelineStage::Copy:
                return D3D12_BARRIER_SYNC_COPY;
            case PipelineStage::None:
            case PipelineStage::Host:
                return D3D12_BARRIER_SYNC_NONE;
            default:
                break;
            }
            return D3D12_BARRIER_SYNC_NONE;
        }

        D3D12_BARRIER_ACCESS AccessBits(Access access)
        {
            switch (access)
            {
            case Access::ColorAttachmentWrite:
            case Access::ColorAttachmentReadWrite:
                return D3D12_BARRIER_ACCESS_RENDER_TARGET;
            case Access::DepthAttachmentReadWrite:
                return D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE;
            case Access::IndirectArgumentRead:
                return D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT;
            case Access::CopyRead:
                return D3D12_BARRIER_ACCESS_COPY_SOURCE;
            case Access::CopyWrite:
                return D3D12_BARRIER_ACCESS_COPY_DEST;
            case Access::ShaderRead:
                return D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
            case Access::ShaderReadWrite:
                return D3D12_BARRIER_ACCESS_UNORDERED_ACCESS;
            case Access::ConstantRead:
                return D3D12_BARRIER_ACCESS_CONSTANT_BUFFER;
            case Access::None:
            case Access::HostRead:
                return D3D12_BARRIER_ACCESS_NO_ACCESS;
            }
            return D3D12_BARRIER_ACCESS_NO_ACCESS;
        }

        D3D12_BARRIER_LAYOUT Layout(ImageLayout layout)
        {
            switch (layout)
            {
            case ImageLayout::ColorAttachment:
                return D3D12_BARRIER_LAYOUT_RENDER_TARGET;
            case ImageLayout::DepthAttachment:
                return D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE;
            case ImageLayout::CopySource:
                return D3D12_BARRIER_LAYOUT_COPY_SOURCE;
            case ImageLayout::CopyDestination:
                return D3D12_BARRIER_LAYOUT_COPY_DEST;
            case ImageLayout::ShaderReadOnly:
                return D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
            case ImageLayout::Present:
                return D3D12_BARRIER_LAYOUT_PRESENT;
            case ImageLayout::Undefined:
                return D3D12_BARRIER_LAYOUT_UNDEFINED;
            }
            return D3D12_BARRIER_LAYOUT_UNDEFINED;
        }

        D3D12_RENDER_PASS_BEGINNING_ACCESS BeginningAccess(AttachmentLoadOp load,
                                                           const D3D12_CLEAR_VALUE& clear)
        {
            switch (load)
            {
            case AttachmentLoadOp::Clear:
                return {.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR, .Clear = {clear}};
            case AttachmentLoadOp::Load:
                return {.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_PRESERVE};
            case AttachmentLoadOp::Discard:
                return {.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_DISCARD};
            }
            return {.Type = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_DISCARD};
        }

        D3D12_RENDER_PASS_ENDING_ACCESS EndingAccess(AttachmentStoreOp store)
        {
            return {.Type = store == AttachmentStoreOp::Store
                                ? D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE
                                : D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD};
        }

        D3D12_TEXTURE_COPY_LOCATION TextureLocation(const Texture& texture,
                                                    TextureSubresource subresource)
        {
            return {.pResource = texture.resource,
                    .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                    .SubresourceIndex = detail::SubresourceIndex(texture.mipCount, subresource)};
        }

        D3D12_TEXTURE_COPY_LOCATION BufferLocation(const Buffer& buffer, Extent2D extent,
                                                   BufferImageLayout layout)
        {
            const D3D12_SUBRESOURCE_FOOTPRINT footprint{DXGI_FORMAT_R8G8B8A8_UNORM, extent.width,
                                                        extent.height, 1, layout.rowPitchBytes};
            return {.pResource = buffer.resource.Get(),
                    .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                    .PlacedFootprint = {.Offset = layout.offsetBytes, .Footprint = footprint}};
        }
    }

    GraphicsCommands::~GraphicsCommands()
    {
        if (owner.retainNative)
        {
            static_cast<void>(list.Detach());
            static_cast<void>(allocator.Detach());
        }
    }

    std::variant<std::unique_ptr<detail::CommandStorage>, RhiError> GraphicsQueue::CreateStorage()
    {
        auto storage = std::make_unique<GraphicsCommands>(owner);
        const auto& device = owner.device;
        auto result = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                     IID_PPV_ARGS(&storage->allocator));
        if (FAILED(result))
        {
            return owner.Error("ID3D12Device::CreateCommandAllocator", "graphics commands", result);
        }
        result =
            device->CreateCommandList1(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                       D3D12_COMMAND_LIST_FLAG_NONE, IID_PPV_ARGS(&storage->list));
        if (FAILED(result))
        {
            return owner.Error("ID3D12Device4::CreateCommandList1",
                               "ID3D12GraphicsCommandList7 for Enhanced Barriers", result);
        }
        return storage;
    }

    std::optional<RhiError> GraphicsCommands::Reset()
    {
        // Neither the allocator nor the list can be reset while the list is recording.
        if (rendering)
        {
            // Cancel can abandon an open interval. Close it before resetting the discarded list.
            EndRendering();
        }
        if (open)
        {
            // A failed Close leaves the command list permanently unusable.
            if (auto error = End())
            {
                return error;
            }
        }
        const auto result = allocator->Reset();
        if (FAILED(result))
        {
            return owner.Error("ID3D12CommandAllocator::Reset", "graphics commands", result);
        }
        return {};
    }

    std::optional<RhiError> GraphicsCommands::Begin()
    {
        const auto result = list->Reset(allocator.Get(), nullptr);
        if (FAILED(result))
        {
            return owner.Error("ID3D12GraphicsCommandList::Reset", "graphics commands", result);
        }
        open = true;
        descriptorHeapsSet = false;
        computeBindingsSet = false;
        graphicsBindingsSet = false;
        return {};
    }

    std::optional<RhiError> GraphicsCommands::End()
    {
        const auto result = list->Close();
        open = false;
        if (FAILED(result))
        {
            return owner.Error("ID3D12GraphicsCommandList::Close", "graphics commands", result);
        }
        return {};
    }

    void GraphicsCommands::Barrier(detail::TextureBackend& texture,
                                   const TextureTransition& transition,
                                   TextureSubresourceRange range)
    {
        const bool discard = transition.before == ImageLayout::Undefined;
        // Discarded contents and empty access scopes can still need execution ordering.
        const D3D12_TEXTURE_BARRIER barrier{
            .SyncBefore = Sync(transition.source.stage),
            .SyncAfter = Sync(transition.destination.stage),
            .AccessBefore =
                discard ? D3D12_BARRIER_ACCESS_NO_ACCESS : AccessBits(transition.source.access),
            .AccessAfter = AccessBits(transition.destination.access),
            .LayoutBefore = Layout(transition.before),
            .LayoutAfter = Layout(transition.after),
            .pResource = static_cast<Texture&>(texture).resource,
            .Subresources = {range.firstMip, range.mipCount, range.firstLayer, range.layerCount, 0,
                             1},
            .Flags =
                discard ? D3D12_TEXTURE_BARRIER_FLAG_DISCARD : D3D12_TEXTURE_BARRIER_FLAG_NONE};
        const D3D12_BARRIER_GROUP group{
            .Type = D3D12_BARRIER_TYPE_TEXTURE, .NumBarriers = 1, .pTextureBarriers = &barrier};
        list->Barrier(1, &group);
    }

    void GraphicsCommands::Barrier(detail::BufferBackend& buffer, AccessScope source,
                                   AccessScope destination)
    {
        // CPU visibility comes from the producing fence and Map.
        if (source.stage == PipelineStage::Host || destination.stage == PipelineStage::Host ||
            (source.stage == PipelineStage::None && destination.stage == PipelineStage::None))
        {
            return;
        }
        const auto& native = static_cast<Buffer&>(buffer);
        const auto syncBefore = Sync(source.stage);
        const auto syncAfter = Sync(destination.stage);
        const auto accessBefore = AccessBits(source.access);
        const auto accessAfter = AccessBits(destination.access);
        if (native.memoryUsage != MemoryUsage::GpuOnly)
        {
            // CPU-visible heaps can have fixed legacy states. A global barrier orders
            // these accesses without referencing a resource with a legacy state.
            const D3D12_GLOBAL_BARRIER barrier{syncBefore, syncAfter, accessBefore, accessAfter};
            const D3D12_BARRIER_GROUP group{
                .Type = D3D12_BARRIER_TYPE_GLOBAL, .NumBarriers = 1, .pGlobalBarriers = &barrier};
            list->Barrier(1, &group);
            return;
        }
        const D3D12_BUFFER_BARRIER barrier{.SyncBefore = syncBefore,
                                           .SyncAfter = syncAfter,
                                           .AccessBefore = accessBefore,
                                           .AccessAfter = accessAfter,
                                           .pResource = native.resource.Get(),
                                           .Size = UINT64_MAX};
        const D3D12_BARRIER_GROUP group{
            .Type = D3D12_BARRIER_TYPE_BUFFER, .NumBarriers = 1, .pBufferBarriers = &barrier};
        list->Barrier(1, &group);
    }

    void GraphicsCommands::BeginRendering(detail::TextureBackend& texture, const TextureDesc& desc,
                                          const ColorAttachmentOps& color,
                                          TextureSubresource target,
                                          const std::optional<detail::DepthTarget>& depth)
    {
        const auto& native = static_cast<Texture&>(texture);
        D3D12_CLEAR_VALUE clearColor{.Format = ColorFormat(desc.format)};
        std::ranges::copy(color.clearColor, clearColor.Color);
        const D3D12_RENDER_PASS_RENDER_TARGET_DESC rtv{
            .cpuDescriptor = native.AttachmentView(native.rtv, target),
            .BeginningAccess = BeginningAccess(color.load, clearColor),
            .EndingAccess = EndingAccess(color.store)};
        D3D12_RENDER_PASS_DEPTH_STENCIL_DESC dsv{};
        if (depth)
        {
            const auto& nativeDepth = static_cast<const Texture&>(depth->texture);
            const D3D12_CLEAR_VALUE clearDepth{.Format = DXGI_FORMAT_D32_FLOAT,
                                               .DepthStencil = {depth->clearDepth, 0}};
            dsv = {
                .cpuDescriptor = nativeDepth.AttachmentView(nativeDepth.dsv, depth->subresource),
                .DepthBeginningAccess = BeginningAccess(depth->load, clearDepth),
                .StencilBeginningAccess = {.Type =
                                               D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_NO_ACCESS},
                .DepthEndingAccess = EndingAccess(depth->store),
                .StencilEndingAccess = {.Type = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_NO_ACCESS}};
        }
        list->BeginRenderPass(1, &rtv, depth ? &dsv : nullptr, D3D12_RENDER_PASS_FLAG_NONE);
        rendering = true;
    }

    void GraphicsCommands::EndRendering()
    {
        list->EndRenderPass();
        rendering = false;
    }

    void GraphicsCommands::Copy(detail::BufferBackend& source, detail::BufferBackend& destination,
                                BufferCopyRegion region)
    {
        list->CopyBufferRegion(static_cast<Buffer&>(destination).resource.Get(),
                               region.destinationOffsetBytes,
                               static_cast<Buffer&>(source).resource.Get(),
                               region.sourceOffsetBytes, region.sizeBytes);
    }

    void GraphicsCommands::Copy(detail::BufferBackend& buffer, detail::TextureBackend& texture,
                                const TextureDesc& desc, BufferImageLayout layout,
                                TextureSubresource subresource)
    {
        const auto& target = static_cast<Texture&>(texture);
        const auto from = BufferLocation(static_cast<Buffer&>(buffer),
                                         GetMipExtent(desc, subresource.mip), layout);
        const auto to = TextureLocation(target, subresource);
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }

    void GraphicsCommands::Copy(detail::TextureBackend& texture, const TextureDesc& desc,
                                detail::BufferBackend& buffer, BufferImageLayout layout,
                                TextureSubresource subresource)
    {
        const auto& source = static_cast<Texture&>(texture);
        const auto from = TextureLocation(source, subresource);
        const auto to = BufferLocation(static_cast<Buffer&>(buffer),
                                       GetMipExtent(desc, subresource.mip), layout);
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
}
