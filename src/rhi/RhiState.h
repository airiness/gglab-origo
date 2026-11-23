#pragma once

#include "Backend.h"

#include <origo/core/DevAssert.h>

#include <list>
#if ORIGO_DEVELOPMENT_BUILD
#include <thread>
#endif

namespace origo::rhi::detail
{
    // Development builds count the objects that borrow an owner's state, so that destroying the
    // owner first is reported.
    struct BorrowCount
    {
#if ORIGO_DEVELOPMENT_BUILD
        size_t live = 0;
#endif
    };

    // A borrowed owner state whose type has a `BorrowCount borrowers` member.
    template <class Owner> class Borrowed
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
    struct Instance::State
    {
        State(BackendKind kind, std::unique_ptr<detail::InstanceBackend> backend)
            : kind(kind), backend(std::move(backend))
        {
        }
        ~State();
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

    struct Surface::State
    {
        State(Instance::State& owner, std::unique_ptr<detail::SurfaceBackend> backend)
            : instance(owner), backend(std::move(backend))
        {
        }
        ~State();

        detail::Borrowed<Instance::State> instance;
        std::unique_ptr<detail::SurfaceBackend> backend;
        detail::BorrowCount borrowers;
    };

    struct Device::State
    {
        State(Instance::State& owner, detail::CreatedDevice created, bool presentation);
        ~State();

        void CheckThread() const { instance->CheckThread(); }
        [[nodiscard]] RhiError RememberFault(RhiError error);
        [[nodiscard]] std::optional<RhiError> Drain();
        void RetainNativeUntilExit();

        detail::Borrowed<Instance::State> instance;
        std::unique_ptr<detail::DeviceBackend> backend;
        AdapterInfo adapter;
        size_t liveChildren = 0;
        std::optional<RhiError> fault;
        bool drained = false;
        bool presentation;
        Queue graphics;
    };

    struct Texture::State : detail::ResourceUse
    {
        State(Device::State& owner, TextureDesc desc) : owner(owner), desc(desc) {}
        Device::State& owner;
        TextureDesc desc;
        std::unique_ptr<detail::TextureBackend> backend;
        bool swapchainImage = false;
        // Command lists may write a swapchain image only between acquire and its submission.
        bool acquired = false;
    };

    struct Buffer::State : detail::ResourceUse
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

        State(Device::State& owner, uint64_t size) : owner(owner), sizeBytes(size) {}
        Device::State& owner;
        uint64_t sizeBytes;
        uint64_t id = detail::TakeObjectId();
        uint64_t copySerial = 0;
        std::unique_ptr<detail::BufferBackend> backend;
        bool mapped = false;
        std::optional<Copy> latestCopy;
    };

    struct Queue::State final : detail::QueueProgress
    {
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
            std::vector<Buffer::State*> readbacks;
            // The acquired swapchain image the batch references, if any.
            detail::ResourceUse* swapchainTarget = nullptr;
            std::optional<ImageLayout> swapchainLayout;

            void Use(const std::shared_ptr<detail::ResourceUse>& resource);
            [[nodiscard]] bool Uses(const detail::ResourceUse* resource) const;
        };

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

        explicit State(Device::State& owner) : owner(owner), backend(owner.backend->Graphics()) {}
        ~State();

        [[nodiscard]] std::variant<size_t, RhiError> AcquireStorage();
        void CompleteThrough(uint64_t value);
        [[nodiscard]] std::optional<RhiError> Poll() override;
        [[nodiscard]] std::variant<CompletionStatus, RhiError> Wait(uint64_t value,
                                                                    uint64_t timeoutNs) override;
        void ReleaseCompletedStorage() override;
        // Always calls the native wait, even for a value already seen complete, so that
        // shutdown confirms its point through the backend.
        [[nodiscard]] std::variant<CompletionStatus, RhiError>
        WaitNative(uint64_t value, uint64_t timeoutNs, detail::WaitKind operation,
                   const char* context);
        [[nodiscard]] detail::CommandStorage& Commands() const;
        // Discards what the pending batch recorded and opens its command storage again.
        [[nodiscard]] std::optional<RhiError> RestartBatch();
        [[nodiscard]] SubmitOutcome SubmitPending(const detail::SubmissionSync* present,
                                                  const char* context, RhiError& error);
        void Settle(bool enqueued);
        void Quarantine();
        // Appends the last submitted and confirmed points to a shutdown error.
        [[nodiscard]] RhiError DescribeCompletion(RhiError error) const;

        Device::State& owner;
        detail::QueueBackend& backend;
        uint64_t id = detail::TakeObjectId();
        uint64_t submitted = 0;
        uint64_t completed = 0;

        [[nodiscard]] uint64_t LastSubmitted() const override { return submitted; }
        [[nodiscard]] uint64_t LastCompleted() const override { return completed; }

        struct Storage
        {
            std::unique_ptr<detail::CommandStorage> backend;
            uint64_t lastSubmission = 0;
        };
        std::vector<Storage> storages;
        // Submitted batches are ordered by timeline. A pending batch, when present, is last.
        std::list<Batch> batches;
        bool pending = false;
    };

    struct Swapchain::State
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

        State(Device::State& device, Queue& presentQueue, Surface::State& target,
              std::unique_ptr<detail::SwapchainBackend> backend);
        ~State();

        [[nodiscard]] bool Holds(uint64_t acquisitionId, Stage stage) const;
        [[nodiscard]] std::optional<RhiError> CheckToken(const State* owner, uint64_t acquisitionId,
                                                         Stage stage, const char* operation) const;
        [[nodiscard]] detail::ResourceUse* Target();
        void RefreshImages();
        [[nodiscard]] std::variant<const detail::SubmissionSync*, RhiError> PrepareSubmission();
        [[nodiscard]] PresentableImage Submitted(uint64_t value);
        void Lose();
        [[nodiscard]] std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
        Return(AcquiredImage& image, CommandList& list);
        [[nodiscard]] std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
        Release(AcquiredImage& image, CommandList* list);
        [[nodiscard]] bool HasPendingImageUse() const;
        [[nodiscard]] std::optional<RhiError> Drain();
        [[nodiscard]] RhiError DescribeShutdown(RhiError error) const;

        Device::State& owner;
        Queue& presentQueue;
        Queue::State& queue;
        detail::Borrowed<Surface::State> surface;
        std::unique_ptr<detail::SwapchainBackend> backend;
        std::vector<Texture> textures;
        std::optional<Outstanding> outstanding;
        bool drained = false;
        bool retain = false;
    };
}
