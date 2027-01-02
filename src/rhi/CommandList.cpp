#include "RhiImpl.h"
#include "BindingArguments.h"

#include <origo/core/CheckedArithmetic.h>
#include <origo/core/EnumFlags.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        bool IsDrawRange(uint32_t first, uint32_t count)
        {
            return count != 0 && uint64_t{first} + count <= (uint64_t{1} << 32);
        }

        bool FitsViewportAxis(double origin, double length, uint32_t extent)
        {
            return std::isfinite(origin) && std::isfinite(length) && origin >= 0 && length > 0 &&
                   std::min(origin, length) <= extent - std::max(origin, length);
        }

        bool FitsScissorAxis(uint32_t origin, uint32_t length, uint32_t extent)
        {
            return length != 0 && uint64_t{origin} + length <= extent;
        }

        bool IsAttachmentOperation(AttachmentLoadOp load, AttachmentStoreOp store)
        {
            return (load == AttachmentLoadOp::Clear || load == AttachmentLoadOp::Load ||
                    load == AttachmentLoadOp::Discard) &&
                   (store == AttachmentStoreOp::Store || store == AttachmentStoreOp::Discard);
        }

        template <typename QueueState>
        std::optional<RhiError>
        PrepareDraw(QueueState& queue, detail::GraphicsPipelineSlot& pipeline,
                    const BindingArguments& bindings, const Viewport& viewport,
                    const Scissor& scissor, const char* operation, detail::BindingBatch& batch)
        {
            auto& owner = queue.owner;
            const auto& target = queue.GetColorAttachment();
            const auto colorSubresource = queue.GetColorSubresource();
            const auto extent = GetMipExtent(target.desc, colorSubresource.mip);
            if (pipeline.colorFormat != target.desc.format)
            {
                return detail::UsageError(operation,
                                          "pipeline format differs from the active attachment");
            }
            if (pipeline.colorBlend == ColorBlendMode::Alpha &&
                queue.GetColorLoad() == AttachmentLoadOp::Discard)
            {
                return detail::UsageError(
                    operation, "alpha blending requires a cleared or loaded color attachment");
            }
            const auto* depth = queue.GetDepthAttachment();
            const auto depthFormat = depth ? std::optional{depth->desc.format} : std::nullopt;
            if (pipeline.depthFormat != depthFormat)
            {
                return detail::UsageError(
                    operation, "pipeline depth format differs from the active attachment");
            }
            if (!FitsViewportAxis(viewport.x, viewport.width, extent.width) ||
                !FitsViewportAxis(viewport.y, viewport.height, extent.height))
            {
                return detail::UsageError(operation, "viewport is outside the active attachment");
            }
            if (!FitsScissorAxis(scissor.x, scissor.width, extent.width) ||
                !FitsScissorAxis(scissor.y, scissor.height, extent.height))
            {
                return detail::UsageError(operation, "scissor is outside the active attachment");
            }
            if (auto error = detail::BindingAccess::Prepare(
                    owner.resources, *owner.descriptors, bindings, pipeline.bindings, operation,
                    batch, &target, depth, colorSubresource, queue.GetDepthSubresource()))
            {
                return error;
            }
            batch.uses.push_back(&pipeline);
            return {};
        }

        bool IsAccessScope(AccessScope scope,
                           const std::optional<detail::DeviceDescriptors>& descriptors)
        {
            if (core::HasAnyFlags(scope.stage, PipelineStage::MeshShader) &&
                (!descriptors || !descriptors->GetInfo().meshShader))
            {
                return false;
            }
            if (IsShaderReadStages(scope.stage) &&
                (scope.access == Access::ShaderRead || scope.access == Access::ConstantRead))
            {
                return true;
            }
            switch (scope.stage)
            {
            case PipelineStage::None:
                return scope.access == Access::None;
            case PipelineStage::ColorAttachmentOutput:
                return scope.access == Access::None ||
                       scope.access == Access::ColorAttachmentWrite ||
                       scope.access == Access::ColorAttachmentReadWrite;
            case PipelineStage::DepthTests:
                return scope.access == Access::None ||
                       scope.access == Access::DepthAttachmentReadWrite;
            case PipelineStage::Copy:
                return scope.access == Access::CopyRead || scope.access == Access::CopyWrite;
            case PipelineStage::Host:
                return scope.access == Access::HostRead;
            case PipelineStage::DrawIndirect:
                return scope.access == Access::IndirectArgumentRead;
            case PipelineStage::MeshShader:
            case PipelineStage::VertexShader:
            case PipelineStage::FragmentShader:
            case PipelineStage::ComputeShader:
                return scope.access == Access::None ||
                       (scope.stage == PipelineStage::ComputeShader &&
                        scope.access == Access::ShaderReadWrite);
            }
            return false;
        }

        bool IsTextureLayout(const detail::TextureSlot& texture, ImageLayout layout)
        {
            switch (layout)
            {
            case ImageLayout::Undefined:
                return true;
            case ImageLayout::ColorAttachment:
                return core::HasAnyFlags(texture.desc.usage, TextureUsage::ColorAttachment);
            case ImageLayout::DepthAttachment:
                return texture.desc.usage == TextureUsage::DepthAttachment;
            case ImageLayout::CopySource:
                return core::HasAnyFlags(texture.desc.usage, TextureUsage::CopySource);
            case ImageLayout::CopyDestination:
                return core::HasAnyFlags(texture.desc.usage, TextureUsage::CopyDestination);
            case ImageLayout::Present:
                return texture.swapchainImage;
            case ImageLayout::ShaderReadOnly:
                return core::HasAnyFlags(texture.desc.usage, TextureUsage::Sampled);
            }
            return false;
        }

        template <typename QueueState>
        std::optional<RhiError> UseTexture(QueueState& queue, detail::TextureSlot& texture,
                                           const char* operation)
        {
            if (texture.swapchainImage)
            {
                return queue.UseSwapchainImage(texture, operation);
            }
            queue.UseResource(texture);
            return {};
        }

        bool IsTextureScope(TextureUsage usage, ImageLayout layout, AccessScope scope)
        {
            if (usage == TextureUsage::DepthAttachment)
            {
                if (layout == ImageLayout::Undefined)
                {
                    return scope.access == Access::None &&
                           (scope.stage == PipelineStage::None ||
                            scope.stage == PipelineStage::DepthTests);
                }
                return layout == ImageLayout::DepthAttachment &&
                       scope.stage == PipelineStage::DepthTests &&
                       scope.access == Access::DepthAttachmentReadWrite;
            }
            if (scope.stage == PipelineStage::DepthTests)
            {
                return false;
            }
            if (layout == ImageLayout::Undefined)
            {
                return scope.access == Access::None;
            }
            switch (scope.access)
            {
            case Access::None:
                // D3D12 texture barriers need an undefined layout on a NO_ACCESS side with sync.
                return scope.stage == PipelineStage::None;
            case Access::ColorAttachmentWrite:
            case Access::ColorAttachmentReadWrite:
                return layout == ImageLayout::ColorAttachment &&
                       core::HasAnyFlags(usage, TextureUsage::ColorAttachment);
            case Access::CopyRead:
                return layout == ImageLayout::CopySource &&
                       core::HasAnyFlags(usage, TextureUsage::CopySource);
            case Access::CopyWrite:
                return layout == ImageLayout::CopyDestination &&
                       core::HasAnyFlags(usage, TextureUsage::CopyDestination);
            case Access::ShaderRead:
                return layout == ImageLayout::ShaderReadOnly &&
                       core::HasAnyFlags(usage, TextureUsage::Sampled);
            case Access::HostRead:
            case Access::IndirectArgumentRead:
            case Access::ShaderReadWrite:
            case Access::ConstantRead:
            case Access::DepthAttachmentReadWrite:
                return false;
            }
            return false;
        }

        bool IsBufferAccess(const BufferDesc& desc, Access access)
        {
            switch (access)
            {
            case Access::None:
                return true;
            case Access::CopyRead:
                return core::HasAnyFlags(desc.usage, BufferUsage::CopySource);
            case Access::CopyWrite:
                return core::HasAnyFlags(desc.usage, BufferUsage::CopyDestination);
            case Access::HostRead:
                return desc.memoryUsage == MemoryUsage::Readback;
            case Access::ShaderRead:
                return core::HasAnyFlags(desc.usage, BufferUsage::ShaderRead);
            case Access::ShaderReadWrite:
                return core::HasAnyFlags(desc.usage, BufferUsage::ShaderReadWrite);
            case Access::IndirectArgumentRead:
                return core::HasAnyFlags(desc.usage, BufferUsage::IndirectArgument);
            case Access::ConstantRead:
                return core::HasAnyFlags(desc.usage, BufferUsage::ConstantBuffer);
            case Access::ColorAttachmentWrite:
            case Access::ColorAttachmentReadWrite:
            case Access::DepthAttachmentReadWrite:
                return false;
            }
            return false;
        }

        std::optional<RhiError> CheckReadbackDestination(const detail::BufferSlot& buffer,
                                                         const char* operation)
        {
            if (buffer.desc.memoryUsage != MemoryUsage::Readback)
            {
                return detail::UsageError(operation, "destination must use readback memory");
            }
            if (buffer.mapped)
            {
                return detail::UsageError(operation, "destination buffer is mapped");
            }
            if (buffer.copySerial == std::numeric_limits<uint64_t>::max())
            {
                return detail::UsageError(operation, "readback copy serial is exhausted");
            }
            return {};
        }

        std::variant<size_t, RhiError> GetTextureCopySize(const detail::DeviceBackend& backend,
                                                          Extent2D texture,
                                                          const BufferDesc& buffer,
                                                          BufferImageLayout layout,
                                                          const char* operation)
        {
            const auto rowBytes = GetRgba8RowBytes(texture.width);
            if (layout.offsetBytes % backend.CopyOffsetAlignment() ||
                layout.rowPitchBytes % backend.CopyRowAlignment() ||
                layout.rowPitchBytes < rowBytes || layout.rowPitchBytes > backend.MaxCopyRowPitch())
            {
                return detail::UsageError(operation, "unsupported offset or row pitch");
            }
            const uint64_t size = detail::GetCopySize(texture, layout.rowPitchBytes);
            if (size == 0 || !core::ContainsByteRange(buffer.sizeBytes, layout.offsetBytes, size))
            {
                return detail::UsageError(operation, "copy layout exceeds the buffer");
            }
            return static_cast<size_t>(size);
        }
    }

    CommandList::CommandList(CommandList&& other) noexcept
        : m_Queue(std::exchange(other.m_Queue, nullptr))
    {
    }

    CommandList::~CommandList()
    {
        if (m_Queue)
        {
            m_Queue->Abandon();
        }
    }

    std::optional<RhiError> CommandList::CheckRecording(const char* operation,
                                                        bool insideRendering) const
    {
        if (!m_Queue)
        {
            return detail::UsageError(operation, "no pending command list");
        }
        return m_Queue->m_Impl->CheckRecording(operation, insideRendering);
    }

    detail::TextureSlot* CommandList::ResolveTarget(TextureHandle handle,
                                                    const AcquiredImage* image) const
    {
        auto& queue = *m_Queue->m_Impl;
        auto* texture = queue.owner.resources.textures.Find(handle);
        if (!texture || texture->swapchainImage != (image != nullptr))
        {
            return nullptr;
        }
        if (image)
        {
            const auto* swapchain = image->m_Owner;
            if (!swapchain || &swapchain->queue != &queue ||
                !swapchain->Holds(image->m_AcquisitionId, Swapchain::Impl::Stage::Acquired) ||
                swapchain->outstanding->generation != image->m_Generation ||
                swapchain->outstanding->imageIndex != image->m_ImageIndex ||
                swapchain->CurrentImage(image->m_ImageIndex) != handle)
            {
                return nullptr;
            }
        }
        return texture;
    }

    std::optional<RhiError> CommandList::Draw(GraphicsPipelineHandle handle,
                                              const BindingArguments& bindings,
                                              const DrawArguments& arguments)
    {
        constexpr auto operation = "draw";
        if (auto error = CheckRecording(operation, true))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        auto& owner = queue.owner;
        auto* pipeline = owner.resources.graphicsPipelines.Find(handle);
        if (!pipeline)
        {
            return detail::UsageError(operation, "graphics pipeline is not live on this device");
        }
        if (!IsDrawRange(arguments.firstVertex, arguments.vertexCount) ||
            !IsDrawRange(arguments.firstInstance, arguments.instanceCount))
        {
            return detail::UsageError(operation, "vertex or instance range is invalid");
        }
        detail::BindingBatch batch;
        if (auto error = PrepareDraw(queue, *pipeline, bindings, arguments.viewport,
                                     arguments.scissor, operation, batch))
        {
            return error;
        }
        queue.RecordDraw(*pipeline, batch, arguments);
        return {};
    }

    std::optional<RhiError>
    CommandList::DrawMeshIndirect(MeshPipelineHandle handle, const BindingArguments& bindings,
                                  const DrawMeshIndirectArguments& arguments)
    {
        constexpr auto operation = "draw mesh indirect";
        if (auto error = CheckRecording(operation, true))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        auto& owner = queue.owner;
        if (!owner.descriptors || !owner.descriptors->GetInfo().meshShader)
        {
            return detail::UsageError(operation, "mesh shaders are not enabled");
        }
        auto* pipeline = owner.resources.meshPipelines.Find(handle);
        if (!pipeline)
        {
            return detail::UsageError(operation, "mesh pipeline is not live on this device");
        }
        auto* buffer = owner.resources.buffers.Find(arguments.buffer);
        if (!buffer || !core::HasAnyFlags(buffer->desc.usage, BufferUsage::IndirectArgument))
        {
            return detail::UsageError(operation,
                                      "expected a live indirect argument buffer on this device");
        }
        if (arguments.offsetBytes % sizeof(uint32_t))
        {
            return detail::UsageError(operation, "argument offset must be a multiple of 4 bytes");
        }
        if (!core::ContainsByteRange(buffer->desc.sizeBytes, arguments.offsetBytes,
                                     sizeof(MeshIndirectRecord)))
        {
            return detail::UsageError(operation, "12-byte argument record exceeds the buffer");
        }
        detail::BindingBatch batch;
        if (auto error = PrepareDraw(queue, *pipeline, bindings, arguments.viewport,
                                     arguments.scissor, operation, batch))
        {
            return error;
        }
        if (std::find(batch.uses.begin(), batch.uses.end(), buffer) != batch.uses.end())
        {
            return detail::UsageError(
                operation, "indirect buffer cannot also be a shader binding of this draw");
        }
        batch.uses.push_back(buffer);
        queue.RecordDrawMeshIndirect(*pipeline, *buffer, batch, arguments);
        return {};
    }

    std::optional<RhiError> CommandList::Dispatch(ComputePipelineHandle handle,
                                                  const BindingArguments& bindings,
                                                  std::array<uint32_t, 3> groupCount)
    {
        constexpr auto operation = "dispatch";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        auto& owner = queue.owner;
        auto* pipeline = owner.resources.computePipelines.Find(handle);
        if (!pipeline)
        {
            return detail::UsageError(operation, "compute pipeline is not live on this device");
        }
        auto& registry = *owner.descriptors;
        const auto limits = owner.backend->GetComputeLimits().groupCount;
        for (size_t axis = 0; axis < groupCount.size(); ++axis)
        {
            if (!groupCount[axis] || groupCount[axis] > limits[axis])
            {
                return detail::UsageError(operation, "workgroup count is out of range");
            }
        }
        detail::BindingBatch batch;
        if (auto error = detail::BindingAccess::Prepare(owner.resources, registry, bindings,
                                                        pipeline->bindings, operation, batch))
        {
            return error;
        }
        batch.uses.push_back(pipeline);
        queue.RecordDispatch(*pipeline, batch, groupCount);
        return {};
    }

    std::optional<RhiError> CommandList::Barrier(TextureHandle texture,
                                                 const TextureTransition& transition)
    {
        return RecordBarrier(texture, nullptr, transition);
    }

    std::optional<RhiError> CommandList::Barrier(TextureHandle texture,
                                                 TextureSubresourceRange range,
                                                 const TextureTransition& transition)
    {
        return RecordBarrier(texture, nullptr, transition, range);
    }

    std::optional<RhiError> CommandList::Barrier(const AcquiredImage& image,
                                                 const TextureTransition& transition)
    {
        return RecordBarrier(image.m_Texture, &image, transition);
    }

    std::optional<RhiError>
    CommandList::RecordBarrier(TextureHandle handle, const AcquiredImage* image,
                               const TextureTransition& transition,
                               std::optional<TextureSubresourceRange> selectedRange)
    {
        constexpr const char* operation = "texture barrier";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        auto* texture = ResolveTarget(handle, image);
        if (!texture)
        {
            return detail::UsageError(operation, "texture handle or acquisition is invalid");
        }
        if (transition.after == ImageLayout::Undefined ||
            !IsAccessScope(transition.source, queue.owner.descriptors) ||
            !IsAccessScope(transition.destination, queue.owner.descriptors) ||
            (!queue.owner.descriptors && (IsShaderReadStages(transition.source.stage) ||
                                          IsShaderReadStages(transition.destination.stage))) ||
            !IsTextureScope(texture->desc.usage, transition.before, transition.source) ||
            !IsTextureScope(texture->desc.usage, transition.after, transition.destination) ||
            !IsTextureLayout(*texture, transition.before) ||
            !IsTextureLayout(*texture, transition.after))
        {
            return detail::UsageError(operation, "unsupported texture transition");
        }
        const auto range = selectedRange.value_or(
            TextureSubresourceRange{0, texture->desc.mipCount, 0, texture->desc.layerCount});
        if (!detail::Contains(texture->desc, range))
        {
            return detail::UsageError(operation, "texture barrier range is out of bounds");
        }
        bool layoutsAgree = true;
        if (transition.before != ImageLayout::Undefined)
        {
            detail::ForEachSubresource(range,
                                       [&](TextureSubresource subresource)
                                       {
                                           const auto& pending =
                                               texture->PendingLayout(subresource);
                                           layoutsAgree &= !pending || pending == transition.before;
                                       });
        }
        if (!layoutsAgree)
        {
            return detail::UsageError(operation, "the old layout disagrees with this batch");
        }
        if (auto error = UseTexture(queue, *texture, operation))
        {
            return error;
        }
        queue.RecordTextureBarrier(*texture, transition, range);
        return {};
    }

    std::optional<RhiError> CommandList::Barrier(BufferHandle handle, AccessScope source,
                                                 AccessScope destination)
    {
        constexpr const char* operation = "buffer barrier";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        auto* buffer = queue.owner.resources.buffers.Find(handle);
        if (!buffer)
        {
            return detail::UsageError(operation, "buffer handle is invalid");
        }
        if (buffer->mapped)
        {
            return detail::UsageError(operation, "buffer is mapped");
        }
        if (!IsAccessScope(source, queue.owner.descriptors) ||
            !IsAccessScope(destination, queue.owner.descriptors) ||
            source.stage == PipelineStage::DepthTests ||
            destination.stage == PipelineStage::DepthTests ||
            (!queue.owner.descriptors &&
             (IsShaderReadStages(source.stage) || IsShaderReadStages(destination.stage))) ||
            !IsBufferAccess(buffer->desc, source.access) ||
            !IsBufferAccess(buffer->desc, destination.access))
        {
            return detail::UsageError(operation, "unsupported buffer access scope");
        }
        queue.RecordBufferBarrier(*buffer, source, destination);
        return {};
    }

    std::optional<RhiError> CommandList::BeginRendering(TextureHandle target,
                                                        const std::array<float, 4>& color,
                                                        std::optional<TextureHandle> depth)
    {
        return BeginRendering(TextureAttachment{target, {}}, color,
                              depth ? std::optional{TextureAttachment{*depth, {}}} : std::nullopt);
    }

    std::optional<RhiError> CommandList::BeginRendering(const AcquiredImage& image,
                                                        const std::array<float, 4>& color,
                                                        std::optional<TextureHandle> depth)
    {
        return BeginRendering(
            {std::cref(image),
             {.clearColor = color},
             depth ? std::optional{DepthAttachment{{*depth, {}}}} : std::nullopt});
    }

    std::optional<RhiError> CommandList::BeginRendering(TextureAttachment target,
                                                        const std::array<float, 4>& color,
                                                        std::optional<TextureAttachment> depth)
    {
        return BeginRendering({target,
                               {.clearColor = color},
                               depth ? std::optional{DepthAttachment{*depth}} : std::nullopt});
    }

    std::optional<RhiError> CommandList::BeginRendering(const RenderingDesc& desc)
    {
        if (const auto* texture = std::get_if<TextureAttachment>(&desc.color))
        {
            return RecordRendering(*texture, nullptr, desc.colorOps, desc.depth);
        }
        const auto& image = std::get<std::reference_wrapper<const AcquiredImage>>(desc.color).get();
        return RecordRendering({image.m_Texture, {}}, &image, desc.colorOps, desc.depth);
    }

    std::optional<RhiError>
    CommandList::RecordRendering(TextureAttachment attachment, const AcquiredImage* image,
                                 const ColorAttachmentOps& color,
                                 const std::optional<DepthAttachment>& depthAttachment)
    {
        constexpr const char* operation = "begin rendering";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        auto* target = ResolveTarget(attachment.texture, image);
        if (!target)
        {
            return detail::UsageError(operation, "texture handle or acquisition is invalid");
        }
        if (!detail::Contains(target->desc, attachment.subresource))
        {
            return detail::UsageError(operation, "color attachment subresource is out of bounds");
        }
        if (!core::HasAnyFlags(target->desc.usage, TextureUsage::ColorAttachment))
        {
            return detail::UsageError(operation, "target must have color attachment usage");
        }
        if (!IsAttachmentOperation(color.load, color.store))
        {
            return detail::UsageError(operation, "unsupported color load or store operation");
        }
        const auto& layout = target->PendingLayout(attachment.subresource);
        if ((target->swapchainImage || layout) && layout != ImageLayout::ColorAttachment)
        {
            return detail::UsageError(operation, "target must be in the ColorAttachment layout");
        }
        detail::TextureSlot* depth = nullptr;
        if (depthAttachment)
        {
            depth = ResolveTarget(depthAttachment->target.texture, nullptr);
            const auto depthSubresource = depthAttachment->target.subresource;
            if (!depth || depth->desc.format != TextureFormat::D32Float ||
                depth->desc.usage != TextureUsage::DepthAttachment ||
                !detail::Contains(depth->desc, depthSubresource))
            {
                return detail::UsageError(operation, "depth target must be a live D32 attachment");
            }
            if (GetMipExtent(depth->desc, depthSubresource.mip) !=
                GetMipExtent(target->desc, attachment.subresource.mip))
            {
                return detail::UsageError(operation, "color and depth attachment extents differ");
            }
            if (!IsAttachmentOperation(depthAttachment->load, depthAttachment->store) ||
                (depthAttachment->load == AttachmentLoadOp::Clear &&
                 !(depthAttachment->clearDepth >= 0.0f && depthAttachment->clearDepth <= 1.0f)))
            {
                return detail::UsageError(operation,
                                          "unsupported depth load, store or clear value");
            }
            const auto& depthLayout = depth->PendingLayout(depthSubresource);
            if (depthLayout && depthLayout != ImageLayout::DepthAttachment)
            {
                return detail::UsageError(operation,
                                          "depth target must be in the DepthAttachment layout");
            }
        }
        return queue.RecordBeginRendering(*target, attachment.subresource, color, depth,
                                          depthAttachment, operation);
    }

    std::optional<RhiError> CommandList::EndRendering()
    {
        if (auto error = CheckRecording("end rendering", true))
        {
            return error;
        }
        m_Queue->m_Impl->RecordEndRendering();
        return {};
    }

    std::optional<RhiError> CommandList::CopyBuffer(BufferHandle source, BufferHandle destination,
                                                    BufferCopyRegion region)
    {
        auto copied =
            RecordBufferCopy(source, destination, region, MemoryUsage::GpuOnly, "copy buffer");
        if (auto* error = std::get_if<RhiError>(&copied))
        {
            return std::move(*error);
        }
        return {};
    }

    std::variant<ReadbackRecord, RhiError>
    CommandList::CopyBufferToReadback(BufferHandle source, BufferHandle destination,
                                      BufferCopyRegion region)
    {
        auto copied = RecordBufferCopy(source, destination, region, MemoryUsage::Readback,
                                       "copy buffer to readback");
        if (auto* error = std::get_if<RhiError>(&copied))
        {
            return std::move(*error);
        }
        return ReadbackRecord(destination, std::get<uint64_t>(copied));
    }

    std::variant<uint64_t, RhiError> CommandList::RecordBufferCopy(BufferHandle source,
                                                                   BufferHandle destination,
                                                                   BufferCopyRegion region,
                                                                   MemoryUsage destinationMemory,
                                                                   const char* operation)
    {
        if (auto error = CheckRecording(operation, false))
        {
            return std::move(*error);
        }
        auto& queue = *m_Queue->m_Impl;
        auto& buffers = queue.owner.resources.buffers;
        auto* from = buffers.Find(source);
        auto* to = buffers.Find(destination);
        if (!from || !to || from == to)
        {
            return detail::UsageError(operation, "copy requires two distinct valid buffers");
        }
        if (!core::HasAnyFlags(from->desc.usage, BufferUsage::CopySource) ||
            !core::HasAnyFlags(to->desc.usage, BufferUsage::CopyDestination) ||
            to->desc.memoryUsage != destinationMemory)
        {
            return detail::UsageError(operation, "unsupported buffer copy usages");
        }
        if (destinationMemory == MemoryUsage::Readback)
        {
            if (auto error = CheckReadbackDestination(*to, operation))
            {
                return std::move(*error);
            }
        }
        if (region.sizeBytes == 0 ||
            !core::ContainsByteRange(from->desc.sizeBytes, region.sourceOffsetBytes,
                                     region.sizeBytes) ||
            !core::ContainsByteRange(to->desc.sizeBytes, region.destinationOffsetBytes,
                                     region.sizeBytes))
        {
            return detail::UsageError(operation, "invalid copy range");
        }
        return queue.RecordBufferCopy(*from, *to, region);
    }

    std::optional<RhiError> CommandList::CopyBufferToTexture(BufferHandle source,
                                                             TextureHandle destination,
                                                             BufferImageLayout layout)
    {
        return CopyBufferToTexture(source, destination, {}, layout);
    }

    std::optional<RhiError> CommandList::CopyBufferToTexture(BufferHandle source,
                                                             TextureHandle destination,
                                                             TextureSubresource subresource,
                                                             BufferImageLayout layout)
    {
        constexpr const char* operation = "copy buffer to texture";
        if (auto error = CheckRecording(operation, false))
        {
            return error;
        }
        auto& queue = *m_Queue->m_Impl;
        auto* buffer = queue.owner.resources.buffers.Find(source);
        auto* texture = ResolveTarget(destination, nullptr);
        if (!buffer || !texture)
        {
            return detail::UsageError(operation, "copy resource handle is invalid");
        }
        if (!detail::Contains(texture->desc, subresource))
        {
            return detail::UsageError(operation, "copy subresource is out of bounds");
        }
        if (!core::HasAnyFlags(buffer->desc.usage, BufferUsage::CopySource) ||
            !core::HasAnyFlags(texture->desc.usage, TextureUsage::CopyDestination))
        {
            return detail::UsageError(operation, "unsupported buffer to texture copy usages");
        }
        const auto& pending = texture->PendingLayout(subresource);
        if (pending && pending != ImageLayout::CopyDestination)
        {
            return detail::UsageError(operation, "texture must be in the CopyDestination layout");
        }
        auto size =
            GetTextureCopySize(*queue.owner.backend, GetMipExtent(texture->desc, subresource.mip),
                               buffer->desc, layout, operation);
        if (auto* error = std::get_if<RhiError>(&size))
        {
            return std::move(*error);
        }
        queue.RecordTextureUpload(*buffer, *texture, layout, subresource);
        return {};
    }

    std::variant<ReadbackRecord, RhiError>
    CommandList::CopyTextureToBuffer(TextureHandle source, BufferHandle destination,
                                     BufferImageLayout layout)
    {
        return CopyTextureToBuffer(source, {}, destination, layout);
    }

    std::variant<ReadbackRecord, RhiError>
    CommandList::CopyTextureToBuffer(TextureHandle source, TextureSubresource subresource,
                                     BufferHandle destination, BufferImageLayout layout)
    {
        constexpr const char* operation = "copy texture to buffer";
        if (auto error = CheckRecording(operation, false))
        {
            return std::move(*error);
        }
        auto& queue = *m_Queue->m_Impl;
        auto* texture = ResolveTarget(source, nullptr);
        auto* buffer = queue.owner.resources.buffers.Find(destination);
        if (!texture || !buffer)
        {
            return detail::UsageError(operation, "copy resource handle is invalid");
        }
        if (!detail::Contains(texture->desc, subresource))
        {
            return detail::UsageError(operation, "copy subresource is out of bounds");
        }
        if (!core::HasAnyFlags(texture->desc.usage, TextureUsage::CopySource))
        {
            return detail::UsageError(operation, "texture must have copy source usage");
        }
        const auto& pending = texture->PendingLayout(subresource);
        if (pending && pending != ImageLayout::CopySource)
        {
            return detail::UsageError(operation, "texture must be in the CopySource layout");
        }
        if (auto error = CheckReadbackDestination(*buffer, operation))
        {
            return std::move(*error);
        }
        auto size =
            GetTextureCopySize(*queue.owner.backend, GetMipExtent(texture->desc, subresource.mip),
                               buffer->desc, layout, operation);
        if (auto* error = std::get_if<RhiError>(&size))
        {
            return std::move(*error);
        }
        const auto serial = queue.RecordReadbackCopy(*texture, *buffer, layout,
                                                     std::get<size_t>(size), subresource);
        return ReadbackRecord(destination, serial);
    }
}
