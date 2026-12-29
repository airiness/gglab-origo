#pragma once

#include <origo/rendergraph/Capture.h>
#include <origo/rendergraph/GpuTimings.h>
#include <origo/rendergraph/Synchronization.h>
#include <origo/rendergraph/TransientPool.h>
#include <origo/rhi/Swapchain.h>

#include <functional>
#include <memory>

namespace origo::rhi
{
    class Device;
}

namespace origo::rendergraph
{
    class FrozenConstants;

    // The host keeps the state object and physical owner alive until the batch settles.
    class ImportedResource
    {
    public:
        using Handle = std::variant<rhi::TextureHandle, rhi::BufferHandle>;

        explicit ImportedResource(Handle handle, ImportSnapshot state = {},
                                  std::optional<rhi::SyncPoint> lastUse = {});
        ImportedResource(const ImportedResource&) = delete;
        ImportedResource& operator=(const ImportedResource&) = delete;
        [[nodiscard]] const ImportSnapshot& GetSnapshot() const { return m_Snapshot; }
        [[nodiscard]] std::optional<rhi::SyncPoint> GetLastUse() const { return m_LastUse; }
        [[nodiscard]] std::optional<rhi::RhiError>
        WriteBuffer(rhi::Device& device, uint64_t offsetBytes, std::span<const std::byte> bytes);

    private:
        friend class detail::Recorder;
        friend class ExecutionBatch;
        friend class FrozenConstants;
        Handle m_Handle;
        ImportSnapshot m_Snapshot;
        std::optional<rhi::SyncPoint> m_LastUse;
        std::weak_ptr<const FrozenConstants> m_Frozen;
        bool m_RequiresFrozenConstants = false;
    };

    struct ImportBinding
    {
        ResourceIndex resource;
        std::reference_wrapper<ImportedResource> state;
    };

    // Collect repeated declarations of the same slot and owner once. Conflicting owners
    // remain distinct so recording diagnoses the ambiguity instead of silently picking one.
    void AddImportBinding(std::vector<ImportBinding>& bindings, ImportBinding binding);

    struct ViewBinding
    {
        AccessToken access;
        rhi::DescriptorKind kind;
        uint32_t pushOffsetBytes;
        rhi::BufferRange bytes{};
        uint32_t strideBytes = 0;
    };

    struct ConstantBinding
    {
        AccessToken access;
        rhi::BufferRange bytes;
    };

    struct SamplerBinding
    {
        rhi::SamplerHandle sampler;
        uint32_t pushOffsetBytes;
    };

    // A device-created view whose index can be written into constants before recording.
    // Copies share ownership of the original descriptor. The device must outlive them.
    class ImportedStructuredView
    {
    public:
        using Index = rhi::BindlessIndex<rhi::DescriptorKind::StructuredBufferSrv>;

        [[nodiscard]] static std::variant<ImportedStructuredView, rhi::RhiError>
        Create(rhi::Device& device, rhi::BufferHandle buffer, rhi::BufferRange range,
               uint32_t strideBytes);
        [[nodiscard]] Index GetIndex() const;
        [[nodiscard]] rhi::BufferRange GetRange() const;
        [[nodiscard]] uint32_t GetStrideBytes() const;
        [[nodiscard]] bool IsFrom(const rhi::Device& device) const;

    private:
        friend class detail::Recorder;
        struct State;
        explicit ImportedStructuredView(std::shared_ptr<const State> state)
            : m_State(std::move(state))
        {
        }

        std::shared_ptr<const State> m_State;
    };

    // Capture the snapshot after writing the slice and keep its storage unchanged through
    // batch settlement. The manifest lists the original descriptors in the constants' order.
    class FrozenConstants
    {
    public:
        [[nodiscard]] static std::shared_ptr<FrozenConstants>
        Freeze(ImportedResource& owner, rhi::BufferRange slice,
               std::span<const ImportedStructuredView> views);
        FrozenConstants(const FrozenConstants&) = delete;
        FrozenConstants& operator=(const FrozenConstants&) = delete;
        void Release() noexcept { m_Active = false; }
        [[nodiscard]] bool IsActive() const { return m_Active; }
        [[nodiscard]] rhi::BufferRange GetSlice() const { return m_Slice; }
        [[nodiscard]] const ImportSnapshot& GetSnapshot() const { return m_Snapshot; }
        [[nodiscard]] std::span<const ImportedStructuredView> GetViews() const { return m_Views; }

    private:
        friend class detail::Recorder;
        FrozenConstants(const ImportedResource& owner, rhi::BufferRange slice,
                        std::span<const ImportedStructuredView> views);
        const ImportedResource* m_Owner;
        ImportedResource::Handle m_Handle;
        rhi::BufferRange m_Slice;
        ImportSnapshot m_Snapshot;
        std::vector<ImportedStructuredView> m_Views;
        bool m_Active = true;
    };

    struct ImportedViewBinding
    {
        AccessToken access;
        std::reference_wrapper<const ImportedStructuredView> view;
    };

    struct FrozenConstantUse
    {
        std::reference_wrapper<const FrozenConstants> frozen;
        std::span<const ImportedViewBinding> views;
    };

    // Opt in only the push fields needed to explain a command. Offsets refer to the
    // shader ABI, independent of the order in which a pass supplied its views.
    enum class PushFieldKind
    {
        Uint32,
        View
    };

    struct PushField
    {
        std::string_view name;
        uint32_t offsetBytes;
        PushFieldKind kind;
    };

    struct ShaderInputLayout
    {
        uint64_t programId, variantId;
        std::span<const PushField> fields;
    };

    // Push views patch indices in the command's push bytes. Frozen constant views register the
    // original descriptors already encoded in the supplied constant slice, in manifest order.
    struct ShaderBindings
    {
        std::optional<ConstantBinding> constants;
        std::span<const std::byte> push;
        std::span<const ViewBinding> views;
        std::span<const SamplerBinding> samplers;
        std::optional<FrozenConstantUse> frozenConstants;
        const ShaderInputLayout* inputLayout =
            nullptr; // Borrowed only while recording the command.
    };

    class GraphicsContext
    {
    public:
        GraphicsContext(const GraphicsContext&) = delete;
        GraphicsContext& operator=(const GraphicsContext&) = delete;
        [[nodiscard]] std::optional<rhi::RhiError> Draw(AccessToken color,
                                                        rhi::GraphicsPipelineHandle pipeline,
                                                        const rhi::DrawArguments& arguments,
                                                        const ShaderBindings& bindings = {},
                                                        std::string_view name = {});
        // The argument token selects one record. Shader views have their own read tokens.
        [[nodiscard]] std::optional<rhi::RhiError>
        DrawMeshIndirect(AccessToken color, rhi::MeshPipelineHandle pipeline, AccessToken arguments,
                         rhi::Viewport viewport, rhi::Scissor scissor,
                         const ShaderBindings& bindings = {}, std::string_view name = {});

    private:
        friend class detail::Recorder;
        explicit GraphicsContext(detail::Recorder& recorder) : m_Recorder(recorder) {}
        detail::Recorder& m_Recorder;
    };

    class ComputeContext
    {
    public:
        ComputeContext(const ComputeContext&) = delete;
        ComputeContext& operator=(const ComputeContext&) = delete;
        [[nodiscard]] std::optional<rhi::RhiError> Dispatch(rhi::ComputePipelineHandle pipeline,
                                                            std::array<uint32_t, 3> groups,
                                                            const ShaderBindings& bindings = {},
                                                            std::string_view name = {});

    private:
        friend class detail::Recorder;
        explicit ComputeContext(detail::Recorder& recorder) : m_Recorder(recorder) {}
        detail::Recorder& m_Recorder;
    };

    class CopyContext
    {
    public:
        CopyContext(const CopyContext&) = delete;
        CopyContext& operator=(const CopyContext&) = delete;
        [[nodiscard]] std::optional<rhi::RhiError>
        CopyBuffer(AccessToken source, AccessToken destination, rhi::BufferCopyRegion region);
        [[nodiscard]] std::optional<rhi::RhiError>
        CopyBufferToTexture(AccessToken source, AccessToken destination,
                            rhi::BufferImageLayout layout);
        [[nodiscard]] std::optional<rhi::RhiError>
        CopyTextureToReadback(AccessToken source, AccessToken destination,
                              rhi::BufferImageLayout layout);

    private:
        friend class detail::Recorder;
        explicit CopyContext(detail::Recorder& recorder) : m_Recorder(recorder) {}
        detail::Recorder& m_Recorder;
    };

    using GraphicsCallback = std::function<void(GraphicsContext&)>;
    using ComputeCallback = std::function<void(ComputeContext&)>;
    using CopyCallback = std::function<void(CopyContext&)>;
    struct PassCallback
    {
        PassHandle pass;
        std::variant<GraphicsCallback, ComputeCallback, CopyCallback> record;
    };

    struct RecordedReadback
    {
        ResourceIndex resource;
        rhi::BufferHandle buffer;
        rhi::ReadbackRecord record;
    };

    namespace detail
    {
        struct CaptureSlot;
    }

    struct CaptureBudget
    {
        size_t slots;
        uint64_t bytes;
    };

    struct CaptureData
    {
        PlannedCapture capture;
        rhi::SyncPoint point;
        std::optional<rhi::Extent2D> extent;
        // Buffer bytes or tightly packed RGBA8 texels.
        std::vector<std::byte> bytes;
    };

    // The device outlives the pool and any submitted captures. All access is on the device thread.
    class CapturePool
    {
    public:
        CapturePool(rhi::Device& device, CaptureBudget budget);
        CapturePool(const CapturePool&) = delete;
        CapturePool& operator=(const CapturePool&) = delete;

    private:
        friend class detail::Recorder;
        using Slot = std::shared_ptr<detail::CaptureSlot>;
        std::variant<Slot, CaptureErrorCode, rhi::RhiError> Acquire(uint64_t bytes,
                                                                    uint64_t remainingBytes);

        rhi::Device* m_Device;
        CaptureBudget m_Budget;
        std::vector<Slot> m_Slots;
        uint64_t m_Bytes = 0;
    };

    class CaptureReadback
    {
    public:
        CaptureReadback(CaptureReadback&&) noexcept = default;
        CaptureReadback& operator=(CaptureReadback&&) noexcept = default;
        [[nodiscard]] const PlannedCapture& GetCapture() const { return *m_Capture; }
        [[nodiscard]] std::optional<rhi::SyncPoint> GetPoint() const { return m_Point; }
        // Read can be retried after GPU completion. On success the returned bytes own their storage.
        [[nodiscard]] std::variant<CaptureData, rhi::RhiError> Read();
        void Discard() noexcept { m_Slot.reset(); }

    private:
        friend class detail::Recorder;
        friend class ExecutionBatch;
        CaptureReadback(rhi::Device& device, PlannedCapture capture,
                        std::shared_ptr<detail::CaptureSlot> slot, rhi::BufferImageLayout layout);
        [[nodiscard]] rhi::BufferHandle Buffer() const;
        void SetSubmitted(rhi::SyncPoint point) noexcept;
        void Quarantine(rhi::RhiErrorKind kind) noexcept;

        rhi::Device* m_Device;
        // Moving the plan's vectors can allocate iterator proxies. Give the plan a
        // stable owner before recording so submitted tickets can move without allocation.
        std::unique_ptr<PlannedCapture> m_Capture;
        std::shared_ptr<detail::CaptureSlot> m_Slot;
        rhi::BufferImageLayout m_Layout;
        std::optional<rhi::ReadbackRecord> m_Record;
        std::optional<rhi::SyncPoint> m_Point;
    };

    // The device reads the group counts. Keep the pass-local record location instead.
    struct RecordedMeshDraw
    {
        size_t argumentAccess;
        rhi::BufferRange bytes;
        rhi::Viewport viewport;
        rhi::Scissor scissor;
    };

    struct RecordedCommand
    {
        PassIndex pass;
        std::string name;
        std::variant<rhi::DrawArguments, std::array<uint32_t, 3>, RecordedMeshDraw> arguments;
        // Indices of the resolved accesses in this pass's logical plan.
        std::vector<size_t> accesses;
    };

    struct RecordedView
    {
        // Resolve through the recorded command's pass, including both versions for an update.
        size_t access;
        rhi::DescriptorKind kind;
        rhi::BufferRange bytes;
        uint32_t strideBytes;
    };

    struct RecordedPushField
    {
        std::string name;
        std::variant<uint32_t, RecordedView> value;
    };

    struct RecordedShaderInputs
    {
        size_t commandIndex;
        uint64_t programId, variantId;
        std::vector<RecordedPushField> fields;
    };

    enum class ShaderInputStatus
    {
        NotRequested,
        Available,
        InvalidLayout,
        OutOfMemory
    };

    struct RecordedBarrier
    {
        PlannedBarrier barrier;
        std::optional<size_t> capture;
        bool afterCopy = false;
    };

    struct RecordedCapture
    {
        size_t captureIndex; // Index used by the associated observation barriers.
        PlannedCapture capture;
        rhi::AccessScope readbackSource;
        rhi::AccessScope readbackDestination;
    };

    struct GraphRunRecord
    {
        uint32_t schemaVersion = 5;
        std::vector<PassIndex> passes;
        std::vector<TransientAllocation> allocations;
        std::vector<RecordedBarrier> barriers;
        std::vector<RecordedCapture> captures;
        std::vector<RecordedCommand> commands;
        std::optional<rhi::SyncPoint> point;
        // Sparse, in command order. An invalid layout or allocation failure drops
        // this optional evidence for the whole graph without changing execution.
        ShaderInputStatus inputStatus = ShaderInputStatus::NotRequested;
        std::vector<RecordedShaderInputs> shaderInputs;
    };

    struct SubmittedGraph
    {
        rhi::SyncPoint point;
        std::vector<RecordedReadback> readbacks;
        std::vector<CaptureReadback> captures;
    };

    struct SubmitNotEnqueued
    {
        rhi::RhiError error;
    };

    // Return preparation failed or submission was definitely not enqueued. The same batch
    // retains the acquisition and pending list; retry CancelWindow, not SubmitWindow.
    struct ReturnNotEnqueued
    {
        rhi::RhiError error;
    };

    enum class RecordingStage
    {
        Preamble,
        Pass,
        FinalBarriers,
        Timestamps
    };

    struct RecordingFailure
    {
        RecordingStage stage;
        std::optional<PassIndex> pass;
        rhi::RhiErrorKind kind;
    };

    class ExecutionBatch
    {
    public:
        ExecutionBatch(ExecutionBatch&& other) noexcept;
        ExecutionBatch& operator=(ExecutionBatch&&) = delete;
        ~ExecutionBatch();

        [[nodiscard]] const std::optional<rhi::RhiError>& GetRecordingError() const noexcept
        {
            return m_Failure && !m_Recording->error ? m_Recording->fallback : m_Recording->error;
        }
        [[nodiscard]] std::optional<RecordingFailure> GetRecordingFailure() const noexcept
        {
            return m_Failure;
        }
        [[nodiscard]] const SynchronizationPlan& GetSynchronization() const
        {
            return m_Recording->sync;
        }
        [[nodiscard]] std::span<const TransientAllocation> GetTransientAllocations() const
        {
            return m_Recording->run.allocations;
        }
        [[nodiscard]] const GraphRunRecord& GetRunRecord() const { return m_Recording->run; }
        // Transfers the settled recording into existing storage without allocating.
        void TransferRecording(GraphRunRecord& run,
                               SynchronizationPlan* synchronization = nullptr) && noexcept;
        [[nodiscard]] const ExecutionResult& GetExecution() const noexcept { return m_Execution; }
        [[nodiscard]] bool HasPendingList() const { return m_List.has_value(); }
        [[nodiscard]] std::variant<SubmittedGraph, SubmitNotEnqueued, rhi::RhiError>
        Submit(ExecutionObservation* observation = nullptr);
        // On success replace the caller's readbacks by swapping into its existing storage.
        // Rejection and failure leave both output vectors unchanged.
        [[nodiscard]] std::variant<rhi::SyncPoint, SubmitNotEnqueued, rhi::RhiError>
        Submit(std::vector<RecordedReadback>& readbacks, std::vector<CaptureReadback>& captures,
               ExecutionObservation* observation = nullptr);
        [[nodiscard]] std::optional<rhi::RhiError> Cancel();
        // Like Submit, replaces the caller's readback vectors only on success.
        [[nodiscard]] std::variant<rhi::SubmittedImage, SubmitNotEnqueued, rhi::RhiError>
        SubmitWindow(std::vector<RecordedReadback>& readbacks,
                     std::vector<CaptureReadback>& captures,
                     ExecutionObservation* observation = nullptr);
        [[nodiscard]] std::variant<rhi::ReturnedImage, rhi::ReleasedImage, ReturnNotEnqueued,
                                   rhi::RhiError>
        CancelWindow();

    private:
        friend class detail::Recorder;
        struct StateUpdate
        {
            ImportedResource* resource;
            ImportSnapshot snapshot;
        };

        struct Lease
        {
            ResourceIndex resource;
            TransientPool::Entry* entry;
            std::vector<FinalAccess> final;
        };

        void SettlePool(std::optional<rhi::SyncPoint> point, bool faulted) noexcept;
        [[nodiscard]] std::variant<rhi::SyncPoint, SubmitNotEnqueued, rhi::RhiError>
        SubmitOffscreen(ExecutionObservation* observation);
        void BeginSubmission(ExecutionObservation* observation) noexcept;
        void Report(ExecutionObservation* observation, ExecutionStatus status) noexcept;
        void TransferReadbacks(std::vector<RecordedReadback>& readbacks,
                               std::vector<CaptureReadback>& captures) noexcept;
        void SettleSubmission(rhi::SyncPoint point) noexcept;
        void SettleCancellation() noexcept;
        void KeepCancellationOrQuarantine(const rhi::RhiError& error) noexcept;

        // Move only the pointer when handing back a failed batch. Even a vector move can
        // allocate an iterator proxy in a checked standard library.
        struct Recording
        {
            SynchronizationPlan sync;
            std::vector<StateUpdate> updates;
            std::vector<RecordedReadback> readbacks;
            std::vector<Lease> leases;
            GraphRunRecord run;
            std::vector<CaptureReadback> captures;
            std::optional<rhi::RhiError> error;
            std::optional<rhi::RhiError> fallback{rhi::RhiError{
                "record graph", "record failed", {}, rhi::RhiErrorKind::InvalidUsage}};
        };
        explicit ExecutionBatch(rhi::Queue& queue);
        rhi::Queue* m_Queue;
        std::optional<rhi::CommandList> m_List;
        rhi::Swapchain* m_Swapchain = nullptr;
        std::optional<rhi::AcquiredImage> m_Image;
        std::unique_ptr<Recording> m_Recording;
        detail::TimingSlot* m_Timing = nullptr;
        std::optional<RecordingFailure> m_Failure;
        TransientPool* m_Pool = nullptr;
        bool m_CancelOnly = false;
        ExecutionResult m_Execution{};
    };

    using RecordPreamble = std::function<std::optional<rhi::RhiError>()>;

    struct RecordingOptions
    {
        TransientPool* transients = nullptr;
        RecordPreamble preamble{};
        CapturePool* capturePool = nullptr;
        std::span<const CaptureRequest> captures{};
        // Passing an output opts into retry without captures on a capture-specific rejection.
        std::optional<CaptureDiagnostic>* skippedCapture = nullptr;
        TimingRequest* timing = nullptr;
        ExecutionObservation* observation = nullptr;
        bool captureShaderInputs = false;
    };

    using RecordingResult = std::variant<ExecutionBatch, rhi::RhiError, CaptureDiagnostic>;

    [[nodiscard]] RecordingResult RecordOffscreen(const ExecutionPlan& plan, rhi::Device& device,
                                                  std::span<const ImportBinding> imports,
                                                  std::span<const PassCallback> callbacks,
                                                  const RecordingOptions& options);
    [[nodiscard]] RecordingResult
    RecordWindowed(const ExecutionPlan& plan, rhi::Device& device, rhi::Swapchain& swapchain,
                   rhi::AcquiredImage&& image, std::span<const ImportBinding> imports,
                   std::span<const PassCallback> callbacks, const RecordingOptions& options);

    // The plan holds the declared import identities and can be recorded after its Graph is destroyed.
    // Preflight failures return an error. Once a list is acquired, failures return a cancel-only batch.
    // The preamble runs with the acquired list before the first command or pass callback.
    [[nodiscard]] std::variant<ExecutionBatch, rhi::RhiError>
    RecordOffscreen(const ExecutionPlan& plan, rhi::Device& device,
                    std::span<const ImportBinding> imports, std::span<const PassCallback> callbacks,
                    TransientPool* pool = nullptr, const RecordPreamble& preamble = {},
                    ExecutionObservation* observation = nullptr);

    [[nodiscard]] std::variant<ExecutionBatch, rhi::RhiError, CaptureDiagnostic> RecordOffscreen(
        const ExecutionPlan& plan, rhi::Device& device, std::span<const ImportBinding> imports,
        std::span<const PassCallback> callbacks, TransientPool* pool, CapturePool& capturePool,
        std::span<const CaptureRequest> captures, ExecutionObservation* observation = nullptr);

    // A preflight error leaves the acquisition with the caller. A batch owns it until
    // SubmitWindow or CancelWindow returns the token for host presentation.
    [[nodiscard]] std::variant<ExecutionBatch, rhi::RhiError>
    RecordWindowed(const ExecutionPlan& plan, rhi::Device& device, rhi::Swapchain& swapchain,
                   rhi::AcquiredImage&& image, std::span<const ImportBinding> imports,
                   std::span<const PassCallback> callbacks, TransientPool* pool = nullptr,
                   ExecutionObservation* observation = nullptr);

    // Captures share the window batch's submission point. Acquired images are unsupported targets.
    [[nodiscard]] std::variant<ExecutionBatch, rhi::RhiError, CaptureDiagnostic>
    RecordWindowed(const ExecutionPlan& plan, rhi::Device& device, rhi::Swapchain& swapchain,
                   rhi::AcquiredImage&& image, std::span<const ImportBinding> imports,
                   std::span<const PassCallback> callbacks, TransientPool* pool,
                   CapturePool& capturePool, std::span<const CaptureRequest> captures,
                   ExecutionObservation* observation = nullptr);
}
