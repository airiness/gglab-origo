#pragma once

#include <origo/rhi/Pipeline.h>

#include <origo/rhi/AdapterInfo.h>
#include <origo/rhi/Bindless.h>
#include <origo/rhi/Queue.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>

namespace origo::rhi
{
    class Surface;

    struct DeviceDesc
    {
        // Use a graphics queue that also presents to this surface, and enable swapchains. The
        // surface must come from the instance that creates the device.
        const Surface* presentation = nullptr;
        std::optional<BindlessDesc> bindless;
    };

    struct CopyFootprint
    {
        uint32_t rowPitchBytes;
        uint32_t rowPitchAlignment;
        uint32_t offsetAlignment;
        uint64_t sizeBytes;
    };

    class Device
    {
    public:
        Device(Device&&) noexcept;
        ~Device();
        // Settle the last submitted point and close. An outstanding public child or command
        // list is a usage error and leaves the device available for correct shutdown.
        [[nodiscard]] std::optional<RhiError> Shutdown() &&;

        [[nodiscard]] const AdapterInfo& GetAdapterInfo() const;
        // Allocation-independent terminal state, even when diagnostic transport failed.
        [[nodiscard]] std::optional<RhiErrorKind> GetFaultKind() const noexcept;
        [[nodiscard]] Queue& GetGraphicsQueue();
        [[nodiscard]] std::variant<TimestampPage, RhiError> CreateTimestampPage(Queue& queue,
                                                                                uint32_t capacity);
        // Single-buffer byte limit, not a guarantee of available memory.
        [[nodiscard]] uint64_t GetMaxBufferSize() const;
        [[nodiscard]] std::array<uint32_t, 3> GetMaxDispatchGroups() const;
        [[nodiscard]] std::optional<BindlessInfo> GetBindlessInfo() const;
        [[nodiscard]] std::variant<OwnedGraphicsPipeline, RhiError>
        CreateGraphicsPipeline(const GraphicsPipelineDesc& desc);
        [[nodiscard]] std::variant<OwnedMeshPipeline, RhiError>
        CreateMeshPipeline(const MeshPipelineDesc& desc);
        [[nodiscard]] std::variant<OwnedComputePipeline, RhiError>
        CreateComputePipeline(const ComputePipelineDesc& desc);
        [[nodiscard]] std::variant<OwnedDescriptor<DescriptorKind::SampledTexture>, RhiError>
        CreateSampledTextureView(TextureHandle texture, std::string_view debugName = {});
        // A sampled 2D view exposes exactly one mip of a single-layer texture.
        [[nodiscard]] std::variant<OwnedDescriptor<DescriptorKind::SampledTexture>, RhiError>
        CreateSampledTextureView(TextureHandle texture, uint32_t mip, std::string_view debugName);
        [[nodiscard]] std::variant<OwnedDescriptor<DescriptorKind::RawBufferSrv>, RhiError>
        CreateRawBufferSrv(BufferHandle buffer, BufferRange range, std::string_view debugName = {});
        [[nodiscard]] std::variant<OwnedDescriptor<DescriptorKind::StructuredBufferSrv>, RhiError>
        CreateStructuredBufferSrv(BufferHandle buffer, BufferRange range, uint32_t strideBytes,
                                  std::string_view debugName = {});
        [[nodiscard]] std::variant<OwnedDescriptor<DescriptorKind::StructuredBufferUav>, RhiError>
        CreateStructuredBufferUav(BufferHandle buffer, BufferRange range, uint32_t strideBytes,
                                  std::string_view debugName = {});
        [[nodiscard]] std::variant<SamplerLease, RhiError> AcquireSampler(const SamplerDesc& desc);
        [[nodiscard]] std::variant<SamplerHandle, RhiError>
        GetBuiltinSampler(BuiltinSampler sampler) const;

        // A borrowed shader value. The consuming command also needs the live CPU handle.
        template <DescriptorKind Kind>
        [[nodiscard]] std::variant<BindlessIndex<Kind>, RhiError>
        GetBindlessIndex(DescriptorHandle<Kind> handle) const
        {
            auto index = ResolveBindlessIndex(Kind, handle.m_Identity);
            if (const auto* value = std::get_if<uint32_t>(&index))
            {
                return BindlessIndex<Kind>(*value);
            }
            return std::get<RhiError>(std::move(index));
        }
        [[nodiscard]] std::variant<OwnedTexture, RhiError> CreateTexture(const TextureDesc& desc);
        [[nodiscard]] std::variant<OwnedBuffer, RhiError> CreateBuffer(const BufferDesc& desc);
        [[nodiscard]] std::variant<OwnedBuffer, RhiError> CreateReadbackBuffer(uint64_t sizeBytes);
        [[nodiscard]] std::variant<BufferDesc, RhiError> GetBufferDesc(BufferHandle buffer) const;
        [[nodiscard]] std::variant<TextureDesc, RhiError>
        GetTextureDesc(TextureHandle texture) const;
        // Writes synchronously. The whole buffer must be free of pending and in-flight use.
        [[nodiscard]] std::optional<RhiError> WriteBuffer(BufferHandle buffer, uint64_t offsetBytes,
                                                          std::span<const std::byte> bytes);
        // The latest copy must have a submitted host-read barrier and completed GPU use.
        // An existing mapping keeps its bytes valid until it goes out of scope.
        [[nodiscard]] std::variant<ReadbackBufferMapping, RhiError>
        MapReadback(BufferHandle buffer, const ReadbackRecord& record);
        [[nodiscard]] std::variant<CopyFootprint, RhiError>
        GetCopyFootprint(const TextureDesc& desc, uint32_t rowPitchAlignment = 1) const;
        [[nodiscard]] std::variant<CopyFootprint, RhiError>
        GetCopyFootprint(const TextureDesc& desc, TextureSubresource subresource,
                         uint32_t rowPitchAlignment = 1) const;

    private:
        friend class Instance;
        friend class Queue;
        friend class Swapchain;
        friend struct detail::RhiTestAccess;
        friend struct detail::DeviceResources;
        friend class detail::DeviceDescriptors;

        [[nodiscard]] std::optional<RhiError> CheckBindless(const char* operation) const;
        [[nodiscard]] std::variant<uint32_t, RhiError>
        ResolveBindlessIndex(DescriptorKind kind, detail::DescriptorIdentity identity) const;
        template <DescriptorKind Kind>
        [[nodiscard]] std::variant<OwnedDescriptor<Kind>, RhiError>
        CreateBufferView(BufferHandle buffer, BufferRange range, uint32_t strideBytes,
                         std::string_view debugName);

        struct Impl;
        explicit Device(std::unique_ptr<Impl> impl);
        std::unique_ptr<Impl> m_Impl;
    };
}
