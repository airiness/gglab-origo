#pragma once

#include <origo/rhi/Queue.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

namespace origo::rhi
{
    class Device;
    class Surface;
    class PresentableImage;
    struct PresentNotEnqueued;
    struct ReturnedImage;
    struct ReleasedImage;
    struct CancelNotEnqueued;

    // The requested mode must be supported. Creation and rebuild never substitute another mode.
    enum class PresentMode
    {
        Fifo,
        // Both non-FIFO modes require surface support and enabled present fences on Vulkan.
        // Mailbox still synchronizes to vertical blank. DXGI does not support this mode.
        Mailbox,
        // Allows tearing without vertical synchronization. Does not promise a nonblocking Present.
        Immediate
    };

    struct SwapchainDesc
    {
        Extent2D extent;
        PresentMode presentMode = PresentMode::Fifo;
    };

    struct SwapchainInfo
    {
        Extent2D extent;
        uint32_t imageCount;
        TextureFormat format;
        PresentMode presentMode;
        uint64_t generation;
    };

    enum class AcquireStatus
    {
        Timeout,
        NotReady,
        OutOfDate
    };

    enum class PresentStatus
    {
        Presented,
        Suboptimal,
        OutOfDate
    };

    enum class RebuildStatus
    {
        Rebuilt,
        // The window has no drawable area yet.
        Deferred
    };

    // The images of one window surface. The swapchain manages generation retirement.
    // A backend may need to drain and release the current chain before creating its successor.
    class Swapchain
    {
    public:
        // Binds the present queue, which must be the graphics queue of a device created with
        // presentation. The device and surface must outlive the swapchain.
        [[nodiscard]] static std::variant<Swapchain, RhiError>
        Create(Device& device, Queue& presentQueue, Surface& surface, const SwapchainDesc& desc);
        Swapchain(Swapchain&&) noexcept;
        // Settles presentation without reporting. Call Shutdown to see the result.
        ~Swapchain();
        // Final shutdown only. Never close and recreate on the same window binding to
        // bypass a rebuild refusal. Unconfirmed work can require native retention
        // until process exit. A remaining image token is a usage
        // error and leaves the swapchain available. An image that was acquired and never
        // returned is reported after the swapchain closes.
        [[nodiscard]] std::optional<RhiError> Shutdown() &&;

        [[nodiscard]] SwapchainInfo GetInfo() const;
        // Checks that the image is still acquired for this swapchain and queue.
        [[nodiscard]] std::optional<RhiError>
        ValidateAcquiredImage(const Queue& queue, const AcquiredImage& image) const;
        // At most one image is outstanding, from acquire until it is presented. Submit it with
        // the batch that writes it, or return it through CancelAcquired.
        [[nodiscard]] std::variant<AcquiredImage, AcquireStatus, RhiError>
        Acquire(uint64_t timeoutNs);
        // A definite not-enqueued result returns the image. Its point is unchanged, so only the
        // present needs to be repeated.
        [[nodiscard]] std::variant<PresentStatus, PresentNotEnqueued, RhiError>
        Present(PresentableImage&& image);
        // Returns an image without new content. A supplied list must be the present queue's
        // pending batch. Vulkan replaces its commands with a return submission and hands the
        // image back for Present; a definite not-enqueued result returns both. DXGI cancels the
        // list, if supplied, and releases the image immediately.
        [[nodiscard]] std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
        CancelAcquired(AcquiredImage&& image);
        [[nodiscard]] std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
        CancelAcquired(AcquiredImage&& image, CommandList&& list);
        // Waits for submitted work before switching generations. Rejected while an
        // image is outstanding. A backend that needs to destroy the current chain first
        // rejects replacement before retirement if queued presents cannot be proven safe
        // to release. An error need not be retryable. If creation fails after retirement,
        // Acquire can report OutOfDate until a later rebuild succeeds. GetInfo alone cannot
        // establish usability.
        [[nodiscard]] std::variant<RebuildStatus, RhiError> Rebuild(Extent2D extent);

    private:
        friend class Queue;
        friend class AcquiredImage;
        friend class PresentableImage;
        friend class CommandList;

        struct Impl;
        explicit Swapchain(std::unique_ptr<Impl> impl);
        std::unique_ptr<Impl> m_Impl;
    };

    // An acquired image. Destroying it without a submission or return leaves the image
    // outstanding, so the swapchain rejects further acquires and rebuilds.
    class AcquiredImage
    {
    public:
        AcquiredImage(AcquiredImage&& other) noexcept
            : m_Owner(std::exchange(other.m_Owner, nullptr)), m_Texture(other.m_Texture),
              m_AcquisitionId(other.m_AcquisitionId), m_Generation(other.m_Generation),
              m_ImageIndex(other.m_ImageIndex), m_Suboptimal(other.m_Suboptimal)
        {
        }
        AcquiredImage& operator=(AcquiredImage&&) = delete;
        ~AcquiredImage();

        // Pass this token to CommandList to record against the current acquisition.
        [[nodiscard]] uint64_t GetAcquisitionId() const { return m_AcquisitionId; }
        [[nodiscard]] uint64_t GetGeneration() const { return m_Generation; }
        [[nodiscard]] uint32_t GetImageIndex() const { return m_ImageIndex; }
        // The image still presents, but the swapchain no longer matches the surface exactly.
        [[nodiscard]] bool IsSuboptimal() const { return m_Suboptimal; }

    private:
        friend class Swapchain;
        friend class Queue;
        friend class CommandList;

        AcquiredImage(Swapchain::Impl& owner, TextureHandle texture, uint64_t acquisitionId,
                      uint64_t generation, uint32_t imageIndex, bool suboptimal)
            : m_Owner(&owner), m_Texture(texture), m_AcquisitionId(acquisitionId),
              m_Generation(generation), m_ImageIndex(imageIndex), m_Suboptimal(suboptimal)
        {
        }

        Swapchain::Impl* m_Owner;
        TextureHandle m_Texture;
        uint64_t m_AcquisitionId;
        uint64_t m_Generation;
        uint32_t m_ImageIndex;
        bool m_Suboptimal;
    };

    // An image whose content has been submitted. Present it through its swapchain.
    class PresentableImage
    {
    public:
        PresentableImage(PresentableImage&& other) noexcept
            : m_Owner(std::exchange(other.m_Owner, nullptr)),
              m_AcquisitionId(other.m_AcquisitionId), m_Generation(other.m_Generation),
              m_ImageIndex(other.m_ImageIndex)
        {
        }
        PresentableImage& operator=(PresentableImage&&) = delete;
        // Destroying it without presenting leaves the image outstanding.
        ~PresentableImage();

        [[nodiscard]] uint64_t GetAcquisitionId() const { return m_AcquisitionId; }
        [[nodiscard]] uint64_t GetGeneration() const { return m_Generation; }
        [[nodiscard]] uint32_t GetImageIndex() const { return m_ImageIndex; }

    private:
        friend class Swapchain;
        friend class Queue;

        PresentableImage(Swapchain::Impl& owner, uint64_t acquisitionId, uint64_t generation,
                         uint32_t imageIndex)
            : m_Owner(&owner), m_AcquisitionId(acquisitionId), m_Generation(generation),
              m_ImageIndex(imageIndex)
        {
        }

        Swapchain::Impl* m_Owner;
        uint64_t m_AcquisitionId;
        uint64_t m_Generation;
        uint32_t m_ImageIndex;
    };

    struct SubmittedImage
    {
        SyncPoint point;
        PresentableImage image;
    };

    // The queue keeps the same reservation. Submit both again or return the image with the list.
    struct ImageNotEnqueued
    {
        RhiError error;
        CommandList list;
        AcquiredImage image;
    };

    struct PresentNotEnqueued
    {
        RhiError error;
        PresentableImage image;
    };

    // The return submission is enqueued at the point. Present the image to hand it back.
    struct ReturnedImage
    {
        SyncPoint point;
        PresentableImage image;
    };

    // The backend released the image without GPU work.
    struct ReleasedImage
    {
    };

    struct CancelNotEnqueued
    {
        RhiError error;
        AcquiredImage image;
        CommandList list;
    };
}
