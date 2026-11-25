#pragma once

#include "Backend.h"

#include <origo/core/DevAssert.h>

#include <list>
#if ORIGO_DEVELOPMENT_BUILD
#include <thread>
#endif

namespace origo::rhi::detail
{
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

    // Each submitted batch keeps allocation references until its GPU work completes.
    struct ResourceUse
    {
        uint64_t lastSubmittedUse = 0;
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
        Impl(Instance::Impl& owner, detail::CreatedDevice created, bool presentation);
        ~Impl();

        void CheckThread() const { instance->CheckThread(); }
        [[nodiscard]] RhiError RememberFault(RhiError error);
        [[nodiscard]] std::optional<RhiError> Drain();
        void RetainNativeUntilExit();

        detail::Borrowed<Instance::Impl> instance;
        std::unique_ptr<detail::DeviceBackend> backend;
        AdapterInfo adapter;
        size_t liveChildren = 0;
        std::optional<RhiError> fault;
        bool drained = false;
        bool presentation;
        Queue graphics;
    };

    struct Texture::Impl : detail::ResourceUse
    {
        Impl(Device::Impl& owner, TextureDesc desc) : owner(owner), desc(desc) {}
        Device::Impl& owner;
        TextureDesc desc;
        std::unique_ptr<detail::TextureBackend> backend;
        bool swapchainImage = false;
        // Command lists may write a swapchain image only between acquire and its submission.
        bool acquired = false;
    };

    struct Buffer::Impl : detail::ResourceUse
    {
        struct Copy
        {
            TextureDesc texture;
            BufferImageLayout layout;
            size_t sizeBytes;
            uint64_t serial;
            uint64_t completion = 0;
            bool hostReadBarrier = false;
        };

        Impl(Device::Impl& owner, uint64_t size) : owner(owner), sizeBytes(size) {}
        Device::Impl& owner;
        uint64_t sizeBytes;
        uint64_t id = detail::TakeObjectId();
        uint64_t copySerial = 0;
        std::unique_ptr<detail::BufferBackend> backend;
        bool mapped = false;
        std::optional<Copy> latestCopy;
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
        void ReleaseCompletedStorage() override;
        // Always calls the native wait, even for a value already seen complete, so that
        // shutdown confirms its point through the backend.
        [[nodiscard]] std::variant<CompletionStatus, RhiError>
        WaitNative(uint64_t value, uint64_t timeoutNs, const char* context);
        [[nodiscard]] RhiError DescribeTimeout(const char* context) const;
        // Appends the last submitted and confirmed points to a shutdown error.
        [[nodiscard]] RhiError DescribeCompletion(RhiError error) const;

        [[nodiscard]] std::optional<RhiError> BeginBatch();
        [[nodiscard]] bool HasPendingBatch() const { return m_Pending; }
        [[nodiscard]] bool HasPendingUse(const detail::ResourceUse& resource) const;
        [[nodiscard]] bool HasPendingImage() const;
        [[nodiscard]] bool TargetsPendingImage(const detail::ResourceUse& image) const;
        [[nodiscard]] std::optional<ImageLayout>
        PendingImageLayout(const detail::ResourceUse& image) const;
        [[nodiscard]] bool CanSubmitPending() const;
        [[nodiscard]] SubmitOutcome SubmitPending(const detail::SubmissionSync* present,
                                                  const char* context, RhiError& error);
        void DiscardPending() { Settle(false); }

        [[nodiscard]] std::optional<RhiError> CheckRecording(const char* operation,
                                                             bool insideRendering) const;
        void UseResource(const std::shared_ptr<detail::ResourceUse>& resource);
        [[nodiscard]] std::optional<RhiError>
        UseSwapchainImage(const std::shared_ptr<detail::ResourceUse>& image, const char* operation);
        void RecordTextureBarrier(detail::TextureBackend& texture, const detail::ResourceUse& use,
                                  const TextureTransition& transition);
        void RecordBufferBarrier(const std::shared_ptr<Buffer::Impl>& buffer, AccessScope source,
                                 AccessScope destination);
        void RecordBeginRendering(detail::TextureBackend& texture, const TextureDesc& desc,
                                  const std::array<float, 4>& color);
        void RecordEndRendering();
        [[nodiscard]] uint64_t
        RecordReadbackCopy(const std::shared_ptr<detail::ResourceUse>& sourceUse,
                           detail::TextureBackend& source, const TextureDesc& desc,
                           const std::shared_ptr<Buffer::Impl>& destination,
                           BufferImageLayout layout, size_t sizeBytes);
        // Discards the pending recording and replaces it with the backend's return commands.
        [[nodiscard]] std::optional<RhiError>
        RecordImageReturn(const std::shared_ptr<detail::ResourceUse>& image,
                          detail::TextureBackend& texture, const TextureDesc& desc,
                          detail::RecordReturnCommands recordReturn);

        Device::Impl& owner;

    private:
        enum class Recording
        {
            Open,
            Executable,
            Invalid
        };

        struct Batch
        {
            uint64_t value;
            size_t storage;
            Recording recording = Recording::Open;
            bool rendering = false;
            std::vector<std::shared_ptr<detail::ResourceUse>> uses;
            // These pointers are kept alive by uses and are only consumed at batch settlement.
            std::vector<Buffer::Impl*> readbacks;
            // The acquired swapchain image the batch references, if any.
            detail::ResourceUse* swapchainTarget = nullptr;
            std::optional<ImageLayout> swapchainLayout;

            void Use(const std::shared_ptr<detail::ResourceUse>& resource);
            [[nodiscard]] bool Uses(const detail::ResourceUse& resource) const;
        };

        struct Storage
        {
            std::unique_ptr<detail::CommandStorage> backend;
            uint64_t lastSubmission = 0;
        };

        [[nodiscard]] std::variant<size_t, RhiError> AcquireStorage();
        [[nodiscard]] detail::CommandStorage& Commands() const;
        [[nodiscard]] std::optional<RhiError> RestartBatch();
        void CompleteThrough(uint64_t value);
        void Settle(bool enqueued);
        void Quarantine();

        detail::QueueBackend& m_Backend;
        uint64_t m_Id = detail::TakeObjectId();
        uint64_t m_Submitted = 0;
        uint64_t m_Completed = 0;
        std::vector<Storage> m_Storages;
        // Submitted batches are ordered by timeline. A pending batch, when present, is last.
        std::list<Batch> m_Batches;
        bool m_Pending = false;
    };

    struct Swapchain::Impl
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
        [[nodiscard]] const detail::ResourceUse& Target() const;
        void RefreshImages();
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
        std::vector<Texture> textures;
        std::optional<Outstanding> outstanding;
        bool drained = false;
        bool retain = false;
    };
}
