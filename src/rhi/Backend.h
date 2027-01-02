#pragma once

#include <origo/rhi/Instance.h>
#include <origo/rhi/Surface.h>
#include <origo/rhi/Swapchain.h>
#include <origo/shader/BindlessAbi.h>

namespace origo::rhi::detail
{
    constexpr uint64_t kGraphicsWaitTimeoutNs = 5'000'000'000;

    [[nodiscard]] uint64_t TakeObjectId();
    [[nodiscard]] uint64_t TakeDeviceId();
    [[nodiscard]] RhiError UsageError(const char* operation, const char* message);
    [[nodiscard]] bool IsColorTexture(const TextureDesc& desc);
    [[nodiscard]] bool IsTextureShape(const TextureDesc& desc);
    [[nodiscard]] uint64_t GetCopySize(Extent2D extent, uint32_t rowPitchBytes);

    inline bool Contains(const TextureDesc& desc, TextureSubresource subresource)
    {
        return subresource.mip < desc.mipCount && subresource.layer < desc.layerCount;
    }

    inline bool Contains(const TextureDesc& desc, TextureSubresourceRange range)
    {
        return range.mipCount && range.layerCount && range.firstMip < desc.mipCount &&
               range.mipCount <= desc.mipCount - range.firstMip &&
               range.firstLayer < desc.layerCount &&
               range.layerCount <= desc.layerCount - range.firstLayer;
    }

    inline uint32_t SubresourceIndex(uint32_t mipCount, TextureSubresource subresource)
    {
        return subresource.mip + subresource.layer * mipCount;
    }

    template <typename Visit> void ForEachSubresource(TextureSubresourceRange range, Visit&& visit)
    {
        for (uint32_t layer = range.firstLayer; layer < range.firstLayer + range.layerCount;
             ++layer)
        {
            for (uint32_t mip = range.firstMip; mip < range.firstMip + range.mipCount; ++mip)
            {
                visit(TextureSubresource{mip, layer});
            }
        }
    }

    struct TextureBackend
    {
        virtual ~TextureBackend() = default;
    };

    struct BufferBackend
    {
        virtual ~BufferBackend() = default;
        virtual std::optional<RhiError> Write(uint64_t offset,
                                              std::span<const std::byte> bytes) = 0;
        // Set failureKind before allocating a native read diagnostic. A throw before
        // classification leaves the caller's conservative default in place.
        virtual std::variant<std::span<const std::byte>, RhiError>
        Map(uint64_t offset, size_t size, RhiErrorKind& failureKind) = 0;
        virtual void Unmap() = 0;
    };

    // A swapchain may provide native waits and signals for the synchronous call to Submit.
    struct SubmissionSync
    {
    protected:
        ~SubmissionSync() = default;
    };

    enum class BindPoint
    {
        Compute,
        Graphics
    };

    struct DepthTarget
    {
        TextureBackend& texture;
        TextureSubresource subresource;
        AttachmentLoadOp load;
        AttachmentStoreOp store;
        float clearDepth;
    };

    struct PipelineBackend;

    struct CommandStorage
    {
        virtual ~CommandStorage() = default;
        // Discards the recorded commands in any recording state, including while recording. The
        // GPU must have finished every earlier submission of this storage.
        virtual std::optional<RhiError> Reset() = 0;
        virtual std::optional<RhiError> Begin() = 0;
        virtual std::optional<RhiError> End() = 0;
        virtual void Barrier(TextureBackend& texture, const TextureTransition& transition,
                             TextureSubresourceRange range = {}) = 0;
        virtual void Barrier(BufferBackend& buffer, AccessScope source,
                             AccessScope destination) = 0;
        virtual void BeginRendering(TextureBackend& texture, const TextureDesc& desc,
                                    const ColorAttachmentOps& color, TextureSubresource target = {},
                                    const std::optional<DepthTarget>& depth = {}) = 0;
        virtual void EndRendering() = 0;
        virtual void Dispatch(std::array<uint32_t, 3> groupCount) = 0;
        virtual void Draw(const DrawArguments& arguments) = 0;
        virtual void DrawMeshIndirect(PipelineBackend& pipeline, BufferBackend& buffer,
                                      const DrawMeshIndirectArguments& arguments) = 0;
        virtual void Copy(BufferBackend& source, BufferBackend& destination,
                          BufferCopyRegion region) = 0;
        virtual void Copy(BufferBackend& buffer, TextureBackend& texture, const TextureDesc& desc,
                          BufferImageLayout layout, TextureSubresource subresource) = 0;
        virtual void Copy(TextureBackend& texture, const TextureDesc& desc, BufferBackend& buffer,
                          BufferImageLayout layout, TextureSubresource subresource) = 0;
    };

    struct DescriptorBackend
    {
        virtual ~DescriptorBackend() = default;
    };

    struct BoundDescriptor
    {
        DescriptorKind kind;
        uint32_t index;
    };

    struct BoundConstants
    {
        BufferBackend* buffer;
        BufferRange range;
    };

    struct PreparedBindings
    {
        std::optional<BoundConstants> constants;
        std::array<std::byte, shader::bindless::kPushDataSizeBytes> push{};
        std::span<const BoundDescriptor> descriptors;
    };

    struct BindingRequirements
    {
        uint64_t passSizeBytes = 0;
        size_t pushSizeBytes = 0;
    };

    struct PipelineBackend
    {
        virtual ~PipelineBackend() = default;
        virtual void Bind(CommandStorage& commands) = 0;
    };

    using PipelineResult = std::variant<std::unique_ptr<PipelineBackend>, RhiError>;

    struct ComputeLimits
    {
        std::array<uint32_t, 3> localSize;
        uint32_t invocations;
        std::array<uint32_t, 3> groupCount;
    };

    // Vertex and mesh pipelines share the fragment, attachment and fixed-function state.
    struct RasterPipelineDesc
    {
        const PipelineShader& geometry;
        const PipelineShader& fragment;
        TextureFormat colorFormat;
        CullMode cullMode;
        std::optional<TextureFormat> depthFormat;
        ColorBlendMode colorBlend;
    };

    struct BindlessBackend
    {
        using WriteResult = std::variant<std::unique_ptr<DescriptorBackend>, RhiError>;

        virtual ~BindlessBackend() = default;
        virtual BindlessInfo GetInfo() const = 0;
        virtual PipelineResult CreatePipeline(const ComputePipelineDesc& desc) = 0;
        virtual PipelineResult CreatePipeline(const RasterPipelineDesc& desc) = 0;
        // A successful slot write can carry a native view or sampler that must outlive its use.
        virtual WriteResult WriteTexture(uint32_t index, TextureBackend& texture, uint32_t mip) = 0;
        virtual WriteResult WriteBuffer(uint32_t index, DescriptorKind kind, BufferBackend& buffer,
                                        BufferRange range, uint32_t strideBytes) = 0;
        virtual WriteResult WriteSampler(uint32_t index, const SamplerDesc& desc) = 0;
        // Consume arguments during recording. No span is retained by the native command storage.
        virtual void RecordBindings(CommandStorage& storage, const PreparedBindings& bindings,
                                    BindPoint point) = 0;
        // Keep the storage and any issued native payloads alive when their C++ wrappers are destroyed.
        virtual void RetainNativeUntilExit() = 0;
    };

    // A documented native failure with no queue side effects.
    struct NativeNotEnqueued
    {
        RhiError error;
    };

    // Set the disposition before formatting any native diagnostics. If an exception
    // escapes before the backend establishes an outcome, ordinary recycling is unsafe.
    enum class SubmitState
    {
        ExecutionUnknown,
        DeviceLost,
        NotEnqueued,
        Enqueued
    };

    struct NativeSubmission
    {
        SubmitState state = SubmitState::ExecutionUnknown;
        RhiError error;
    };

    struct TimestampBackend
    {
        virtual ~TimestampBackend() = default;
        virtual std::optional<RhiError> Reset(CommandStorage& commands, uint32_t count) = 0;
        virtual std::optional<RhiError> Write(CommandStorage& commands, uint32_t index) = 0;
        virtual std::optional<RhiError> Resolve(CommandStorage& commands, uint32_t count) = 0;
        virtual std::optional<RhiError> Read(std::span<uint64_t> ticks,
                                             RhiErrorKind& failureKind) = 0;
    };

    using TimestampPageResult = std::variant<std::unique_ptr<TimestampBackend>, RhiError>;

    struct QueueBackend
    {
        virtual ~QueueBackend() = default;
        virtual std::variant<TimestampCapabilities, RhiError> TimestampClock() = 0;
        virtual TimestampPageResult CreateTimestampPage(uint32_t capacity) = 0;
        virtual uint64_t MaxSignalValue() const { return UINT64_MAX; }
        virtual std::variant<std::unique_ptr<CommandStorage>, RhiError> CreateStorage() = 0;
        virtual std::variant<uint64_t, RhiError> Query() = 0;
        // Preserve a confirmed loss even when the wait report cannot be constructed.
        virtual std::variant<CompletionStatus, RhiError> Wait(uint64_t value, uint64_t timeoutNs,
                                                              const char* context,
                                                              RhiErrorKind& failureKind) = 0;
        virtual RhiError DescribeTimeout(const char* context) const = 0;
        virtual void Submit(CommandStorage& commands, uint64_t value, const SubmissionSync* sync,
                            const char* context, NativeSubmission& submission) = 0;
    };

    // WSI can read confirmed work and request a poll or wait. Only the shared queue settles batches.
    struct QueueProgress
    {
        virtual uint64_t LastSubmitted() const = 0;
        virtual uint64_t LastCompleted() const = 0;
        virtual std::optional<RhiError> Poll() = 0;
        virtual std::variant<CompletionStatus, RhiError> Wait(uint64_t value,
                                                              uint64_t timeoutNs) = 0;
        // A native loss remains conclusive even if constructing its diagnostic throws.
        virtual void ConfirmDeviceLoss() noexcept = 0;
        // Drop closed storage after completion so it cannot reference retired back buffers.
        virtual void ReleaseCompletedStorage() = 0;

    protected:
        ~QueueProgress() = default;
    };

    struct SurfaceBackend
    {
        virtual ~SurfaceBackend() = default;
    };

    struct AcquiredIndex
    {
        uint32_t index;
        bool suboptimal;
    };

    struct NativePresentError
    {
        RhiError error;
        bool returned;
    };

    using NativePresentResult =
        std::variant<PresentStatus, NativeNotEnqueued, NativePresentError, RhiError>;

    using RecordReturnCommands = void (*)(CommandStorage& commands, TextureBackend& texture,
                                          const TextureDesc& desc);

    struct SwapchainImageLifetime
    {
        virtual void RetireImages(uint64_t generation) = 0;
        virtual void ReleaseImages(uint64_t generation) = 0;

    protected:
        ~SwapchainImageLifetime() = default;
    };

    struct SwapchainBackend
    {
        virtual ~SwapchainBackend() = default;
        void SetImageLifetime(SwapchainImageLifetime& lifetime) { m_ImageLifetime = &lifetime; }
        virtual SwapchainInfo GetInfo() const = 0;
        virtual std::unique_ptr<TextureBackend> BorrowImage(uint32_t index) = 0;
        virtual std::variant<AcquiredIndex, AcquireStatus, RhiError>
        Acquire(uint64_t timeoutNs, QueueProgress& progress) = 0;
        virtual std::variant<const SubmissionSync*, RhiError> PrepareSubmit(uint32_t index) = 0;
        virtual void Submitted(uint32_t index, uint64_t value) = 0;
        // Null releases the acquisition without a submission. Otherwise the recorder writes
        // commands that leave the image presentable in the open batch supplied by the queue.
        virtual RecordReturnCommands GetReturnRecorder() const = 0;
        // Record the queue effect before formatting an error. Enqueued includes a
        // returned image even when it will not be displayed.
        virtual NativePresentResult Present(uint32_t index, QueueProgress& progress,
                                            SubmitState& disposition) = 0;
        virtual std::variant<RebuildStatus, RhiError> Rebuild(Extent2D extent,
                                                              QueueProgress& progress) = 0;
        virtual std::optional<RhiError> DrainPresentation(QueueProgress& progress) = 0;

    protected:
        void RetireImageBorrows(uint64_t generation)
        {
            if (m_ImageLifetime)
            {
                m_ImageLifetime->RetireImages(generation);
            }
        }
        void ReleaseImageBorrows(uint64_t generation)
        {
            if (m_ImageLifetime)
            {
                m_ImageLifetime->ReleaseImages(generation);
            }
        }

    private:
        SwapchainImageLifetime* m_ImageLifetime = nullptr;
    };

    struct DeviceBackend
    {
        virtual ~DeviceBackend() = default;
        virtual QueueBackend& Graphics() = 0;
        virtual ComputeLimits GetComputeLimits() const = 0;
        virtual Extent2D MaxColorExtent() const = 0;
        virtual uint64_t MaxBufferSize() const = 0;
        virtual uint32_t CopyRowAlignment() const = 0;
        virtual uint32_t CopyOffsetAlignment() const = 0;
        virtual uint32_t MaxCopyRowPitch() const = 0;
        virtual std::variant<std::unique_ptr<TextureBackend>, RhiError>
        CreateTexture(const TextureDesc& desc) = 0;
        virtual std::variant<std::unique_ptr<BufferBackend>, RhiError>
        CreateBuffer(const BufferDesc& desc) = 0;
#if ORIGO_RHI_HAS_PRESENTATION
        virtual std::variant<std::unique_ptr<SwapchainBackend>, RhiError>
        CreateSwapchain(SurfaceBackend& surface, const SwapchainDesc& desc) = 0;
#else
        virtual std::variant<std::unique_ptr<SwapchainBackend>, RhiError>
        CreateSwapchain(SurfaceBackend&, const SwapchainDesc&)
        {
            return UsageError("create swapchain", "presentation is unavailable in this build");
        }
#endif
        virtual void RetainNativeUntilExit() = 0;
    };

    struct CreatedDevice
    {
        std::unique_ptr<DeviceBackend> backend;
        AdapterInfo info;
        std::unique_ptr<BindlessBackend> bindless;
    };

#if ORIGO_RHI_HAS_PRESENTATION
    struct WindowBorrow;
#endif

    struct InstanceBackend
    {
        virtual ~InstanceBackend() = default;
        virtual const std::vector<BackendDetail>& GetBackendDetails() const = 0;
        // A successful enumeration replaces the native candidate table. The shared instance
        // assigns ids whose indices refer to that table.
        virtual std::variant<std::vector<AdapterCandidate>, RhiError>
        Enumerate(const SurfaceBackend* surface) = 0;
        virtual std::variant<CreatedDevice, AdapterRejection, RhiError>
        CreateDevice(uint32_t index, const SurfaceBackend* surface) = 0;
        virtual std::variant<std::vector<AdapterCandidate>, RhiError>
        EnumerateBindless(const SurfaceBackend* surface, const BindlessDesc& request);
        virtual std::variant<CreatedDevice, AdapterRejection, RhiError>
        CreateBindlessDevice(uint32_t index, const SurfaceBackend* surface,
                             const BindlessDesc& request);
#if ORIGO_RHI_HAS_PRESENTATION
        virtual std::variant<std::unique_ptr<SurfaceBackend>, RhiError>
        CreateSurface(const WindowBorrow& window) = 0;
#endif
        virtual void RetainNativeUntilExit() = 0;
    };

    // Each factory is defined when its backend is enabled.
    [[nodiscard]] std::variant<std::unique_ptr<InstanceBackend>, RhiError>
    CreateVulkanInstance(const InstanceDesc& desc);
    [[nodiscard]] std::variant<std::unique_ptr<InstanceBackend>, RhiError>
    CreateD3D12Instance(const InstanceDesc& desc);
}

namespace origo::rhi
{
    // Builds an instance around a backend that already exists. Instance::Create uses it for the
    // native backends, and the RHI tests use it for a fake one.
    struct InstanceAssembly
    {
        [[nodiscard]] static Instance Assemble(BackendKind kind,
                                               std::unique_ptr<detail::InstanceBackend> backend);
        [[nodiscard]] static detail::InstanceBackend& GetBackend(Instance& instance);
        [[nodiscard]] static Surface
        AssembleSurface(Instance& instance, std::unique_ptr<detail::SurfaceBackend> backend);
    };
}
