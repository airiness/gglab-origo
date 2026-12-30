#pragma once

#include "DescriptorRegistry.h"

#include <origo/core/DevAssert.h>

#if ORIGO_DEVELOPMENT_BUILD
#include <thread>
#endif

namespace origo::rhi::detail
{
    // Only append to the native report. Drop incomplete context if formatting fails.
    template <class Append> void AppendShutdownContext(RhiError& error, Append append) noexcept
    {
        const auto original = error.message.size();
        try
        {
            append();
        }
        catch (...)
        {
            error.message.resize(original);
        }
    }

    struct BindingBatch;

    enum class TimestampState
    {
        Idle,
        Recording,
        Sealed,
        Submitted,
        Failed
    };

    struct TimestampSlot
    {
        std::unique_ptr<TimestampBackend> backend;
        std::vector<uint64_t> scratch;
        TimestampRecording recording{};
        TimestampState state = TimestampState::Idle;
        uint32_t written = 0;
        uint64_t submitted = 0;
        bool released = false;
    };

    // Development builds count the objects that borrow an owner's implementation, so that
    // destroying the owner first is reported.
    struct BorrowCount
    {
#if ORIGO_DEVELOPMENT_BUILD
        size_t live = 0;
#endif
    };

    // A borrowed owner implementation whose type has a `BorrowCount borrowers` member.
    template <typename Owner> class Borrowed
    {
    public:
        explicit Borrowed(Owner& owner) : m_Owner(&owner)
        {
#if ORIGO_DEVELOPMENT_BUILD
            ++owner.borrowers.live;
#endif
        }
        Borrowed(const Borrowed&) = delete;
        Borrowed& operator=(const Borrowed&) = delete;
        ~Borrowed()
        {
#if ORIGO_DEVELOPMENT_BUILD
            --m_Owner->borrowers.live;
#endif
        }

        [[nodiscard]] Owner& operator*() const { return *m_Owner; }
        [[nodiscard]] Owner* operator->() const { return m_Owner; }

    private:
        Owner* m_Owner;
    };

}

namespace origo::rhi
{
    struct Instance::Impl
    {
        Impl(BackendKind kind, std::unique_ptr<detail::InstanceBackend> backend)
            : kind(kind), backend(std::move(backend))
        {
        }
        ~Impl();
        void CheckThread() const;

        BackendKind kind;
        std::unique_ptr<detail::InstanceBackend> backend;
        size_t adapterCount = 0;
        uint64_t enumeration = 0;
        detail::BorrowCount borrowers;
#if ORIGO_DEVELOPMENT_BUILD
        std::thread::id ownerThread = std::this_thread::get_id();
#endif
    };

    struct Surface::Impl
    {
        Impl(Instance::Impl& owner, std::unique_ptr<detail::SurfaceBackend> backend)
            : instance(owner), backend(std::move(backend))
        {
        }
        ~Impl();

        detail::Borrowed<Instance::Impl> instance;
        std::unique_ptr<detail::SurfaceBackend> backend;
        detail::BorrowCount borrowers;
    };

    struct Device::Impl
    {
        Impl(Instance::Impl& owner, detail::CreatedDevice created, bool presentation, uint64_t id);
        ~Impl();

        void CheckThread() const { instance->CheckThread(); }
        bool LatchFaultKind(RhiErrorKind kind) noexcept;
        void LatchFault(const RhiError& error);
        [[nodiscard]] RhiError RememberFault(RhiError error);
        [[nodiscard]] std::optional<RhiError> CheckCpuAccess(const detail::BufferSlot& buffer,
                                                             const char* operation);
        [[nodiscard]] std::optional<RhiError> Drain();
        void RetainNativeUntilExit();

        detail::Borrowed<Instance::Impl> instance;
        std::unique_ptr<detail::DeviceBackend> backend;
        AdapterInfo adapter;
        size_t liveChildren = 0;
        // Construct even the empty strings before submission. Debug iterators can allocate.
        RhiError firstFault;
        const RhiError* fault = nullptr;
        bool drained = false;
        bool presentation;
        detail::DeviceResources resources;
        std::optional<detail::DeviceDescriptors> descriptors;
        Queue graphics;
    };

    struct Queue::Impl final : detail::QueueProgress
    {
        enum class SubmitOutcome
        {
            // Settled at the reserved value.
            Enqueued,
            // Finalizing the commands failed before anything was submitted.
            Unfinished,
            // The backend guarantees nothing changed. The batch keeps its reservation.
            NotEnqueued,
            // Execution unknown or device lost. The batch is quarantined.
            Lost
        };

        explicit Impl(Device::Impl& owner) : owner(owner), m_Backend(owner.backend->Graphics()) {}
        ~Impl();

        [[nodiscard]] uint64_t GetId() const { return m_Id; }
        [[nodiscard]] uint64_t LastSubmitted() const override { return m_Submitted; }
        [[nodiscard]] uint64_t LastCompleted() const override { return m_Completed; }
        [[nodiscard]] std::optional<RhiError> Poll() override;
        [[nodiscard]] std::variant<CompletionStatus, RhiError> Wait(uint64_t value,
                                                                    uint64_t timeoutNs) override;
        void ConfirmDeviceLoss() noexcept override
        {
            owner.LatchFaultKind(RhiErrorKind::DeviceLost);
        }
        void ReleaseCompletedStorage() override;
        void ReleaseStorageForShutdown();
        // Always calls the native wait, even for a value already seen complete, so that
        // shutdown confirms its point through the backend.
        [[nodiscard]] std::variant<CompletionStatus, RhiError>
        WaitNative(uint64_t value, uint64_t timeoutNs, const char* context);
        [[nodiscard]] RhiError DescribeTimeout(const char* context) const;
        // Appends the last submitted and confirmed points to a shutdown error.
        void AppendCompletion(RhiError& error) const;

        [[nodiscard]] std::optional<RhiError> BeginBatch();
        void CollectTimestampPages() noexcept;
        void DiscardTimestamps() noexcept;
        [[nodiscard]] bool HasPendingBatch() const { return m_Batch.has_value(); }
        [[nodiscard]] bool HasPendingImage() const;
        [[nodiscard]] bool TargetsPendingImage(const detail::ResourceUse& image) const;
        [[nodiscard]] bool CanSubmitPending() const;
        [[nodiscard]] SubmitOutcome SubmitPending(const detail::SubmissionSync* present,
                                                  const char* context, RhiError& error);
        void DiscardPending();

        [[nodiscard]] std::optional<RhiError> CheckRecording(const char* operation,
                                                             bool insideRendering) const;
        void UseResource(detail::ResourceUse& resource);
        [[nodiscard]] const detail::TextureSlot& GetColorAttachment() const;
        [[nodiscard]] AttachmentLoadOp GetColorLoad() const;
        [[nodiscard]] const detail::TextureSlot* GetDepthAttachment() const;
        [[nodiscard]] TextureSubresource GetColorSubresource() const;
        [[nodiscard]] TextureSubresource GetDepthSubresource() const;
        void RecordDraw(detail::GraphicsPipelineSlot& pipeline, const detail::BindingBatch& batch,
                        const DrawArguments& arguments);
        void RecordDrawMeshIndirect(detail::GraphicsPipelineSlot& pipeline,
                                    detail::BufferSlot& buffer, const detail::BindingBatch& batch,
                                    const DrawMeshIndirectArguments& arguments);
        void RecordDispatch(detail::PipelineSlot& pipeline, const detail::BindingBatch& batch,
                            std::array<uint32_t, 3> groupCount);
        [[nodiscard]] std::optional<RhiError> UseSwapchainImage(detail::TextureSlot& image,
                                                                const char* operation);
        void RecordTextureBarrier(detail::TextureSlot& texture, const TextureTransition& transition,
                                  TextureSubresourceRange range = {});
        void RecordBufferBarrier(detail::BufferSlot& buffer, AccessScope source,
                                 AccessScope destination);
        [[nodiscard]] std::optional<RhiError>
        RecordBeginRendering(detail::TextureSlot& texture, TextureSubresource target,
                             const ColorAttachmentOps& color, detail::TextureSlot* depth,
                             const std::optional<DepthAttachment>& depthAttachment,
                             const char* operation);
        void RecordEndRendering();
        [[nodiscard]] uint64_t RecordBufferCopy(detail::BufferSlot& source,
                                                detail::BufferSlot& destination,
                                                BufferCopyRegion region);
        void RecordTextureUpload(detail::BufferSlot& source, detail::TextureSlot& destination,
                                 BufferImageLayout layout, TextureSubresource subresource);
        [[nodiscard]] uint64_t RecordReadbackCopy(detail::TextureSlot& source,
                                                  detail::BufferSlot& destination,
                                                  BufferImageLayout layout, size_t sizeBytes,
                                                  TextureSubresource subresource);
        // Discards the pending recording and replaces it with the backend's return commands.
        [[nodiscard]] std::optional<RhiError>
        RecordImageReturn(detail::TextureSlot& image, detail::RecordReturnCommands recordReturn);

        Device::Impl& owner;

    private:
        friend struct detail::RhiTestAccess;
        friend class Queue;
        friend class TimestampPage;
        friend class CommandList;
        friend class Device;

        enum class Recording
        {
            Open,
            Executable,
            Invalid
        };

        class BatchResourceUses
        {
        public:
            void Use(detail::ResourceUse& resource);
            void UseBindings(const detail::BindingBatch& batch);
            void UseCopy(detail::ResourceUse& source, detail::ResourceUse& destination,
                         detail::BufferSlot* readback = nullptr);
            void ReserveUses(size_t additional);
            void ReserveImageLayouts(size_t additional);
            void SetImageLayout(detail::TextureSlot& texture, ImageLayout layout,
                                TextureSubresource subresource = {});
            void MarkHostReadBarrier(detail::BufferSlot& buffer);
            void Commit(uint64_t submittedValue);
            void Discard();

        private:
            friend struct detail::RhiTestAccess;

            void ClearPending();

            std::vector<detail::ResourceUse*> m_Uses;
            // Each readback slot is protected by a pending use until settlement.
            std::vector<detail::BufferSlot*> m_Readbacks;
            std::vector<detail::TextureUse> m_TransitionedTextures;
        };

        struct Batch
        {
            uint64_t reservedValue;
            size_t storage;
            Recording recording = Recording::Open;
            detail::TextureSlot* colorAttachment = nullptr;
            TextureSubresource colorSubresource;
            AttachmentLoadOp colorLoad = AttachmentLoadOp::Clear;
            TextureSubresource depthSubresource;
            detail::TextureSlot* depthAttachment = nullptr;
            BatchResourceUses resourceUses;
            detail::TimestampSlot* timestamps = nullptr;
            // The acquired swapchain image the batch references, if any.
            detail::ResourceUse* swapchainTarget = nullptr;
        };

        struct Storage
        {
            std::unique_ptr<detail::CommandStorage> backend;
            uint64_t lastSubmission = 0;
        };

        [[nodiscard]] std::variant<size_t, RhiError> AcquireStorage();
        [[nodiscard]] detail::CommandStorage& Commands() const;
        void RecordBindings(const detail::BindingBatch& batch, detail::BindPoint point);
        [[nodiscard]] std::optional<RhiError> RestartPendingRecording();
        void CompleteThrough(uint64_t value);
        void CommitSubmittedBatch();
        void ReleaseSettledBatch();

        detail::QueueBackend& m_Backend;
        uint64_t m_Id = detail::TakeObjectId();
        uint64_t m_Submitted = 0;
        uint64_t m_Completed = 0;
        std::vector<Storage> m_Storages;
        std::optional<Batch> m_Batch;
        std::optional<TimestampCapabilities> m_TimestampClock;
        std::vector<std::unique_ptr<detail::TimestampSlot>> m_TimestampPages;
        size_t m_ReleasedPages = 0;
    };

    struct Swapchain::Impl final : detail::SwapchainImageLifetime
    {
        enum class Stage
        {
            Acquired,
            Presentable
        };

        struct Outstanding
        {
            uint64_t acquisitionId;
            uint64_t generation;
            uint32_t imageIndex;
            Stage stage = Stage::Acquired;
            // The submitted point once the image is presentable.
            uint64_t point = 0;
            // A token still names the image.
            bool held = true;
        };

        Impl(Device::Impl& device, Queue& presentQueue, Surface::Impl& target,
             std::unique_ptr<detail::SwapchainBackend> backend);
        ~Impl();

        [[nodiscard]] bool Holds(uint64_t acquisitionId, Stage stage) const;
        [[nodiscard]] std::optional<RhiError> CheckToken(const Impl* owner, uint64_t acquisitionId,
                                                         Stage stage, const char* operation) const;
        [[nodiscard]] TextureHandle CurrentImage(uint32_t index) const;
        [[nodiscard]] detail::TextureSlot& Target() const;
        [[nodiscard]] std::optional<RhiError> RefreshImages();
        void RetireImages(uint64_t generation) override;
        void ReleaseImages(uint64_t generation) override;
        [[nodiscard]] std::variant<const detail::SubmissionSync*, RhiError> PrepareSubmission();
        [[nodiscard]] PresentableImage Submitted(uint64_t value);
        void Lose();
        [[nodiscard]] std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
        Return(AcquiredImage& image, CommandList& list, detail::RecordReturnCommands recordReturn);
        [[nodiscard]] std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
        Release(AcquiredImage& image, CommandList* list);
        [[nodiscard]] bool HasPendingImageUse() const;
        [[nodiscard]] std::optional<RhiError> Drain();
        [[nodiscard]] RhiError DescribeShutdown(RhiError error) const;

        Device::Impl& owner;
        Queue& presentQueue;
        Queue::Impl& queue;
        detail::Borrowed<Surface::Impl> surface;
        std::unique_ptr<detail::SwapchainBackend> backend;
        struct Generation
        {
            uint64_t number;
            std::vector<TextureHandle> images;
        };
        std::vector<Generation> generations;
        std::optional<RhiError> registrationError;
        std::optional<Outstanding> outstanding;
        bool needsDrain = true;
        bool retain = false;
    };
}
