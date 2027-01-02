#pragma once

#include "Backend.h"
#include "VulkanQueue.h"
#include "VulkanSwapchainGeneration.h"

namespace origo::rhi::vulkan
{
    struct Device;
    struct Surface;

    struct WindowSwapchain final : detail::SwapchainBackend
    {
        struct PresentConfig
        {
            PresentMode mode;
            VkPresentModeKHR nativeMode;
            const char* name;

            [[nodiscard]] std::optional<RhiError> CheckSurface(const SwapchainSupport& support,
                                                               bool rebuilding) const;
        };

        WindowSwapchain(Device& device, Surface& target, PresentConfig config);
        ~WindowSwapchain() override;

        SwapchainInfo GetInfo() const override { return info; }
        std::unique_ptr<detail::TextureBackend> BorrowImage(uint32_t index) override;
        std::variant<detail::AcquiredIndex, AcquireStatus, RhiError>
        Acquire(uint64_t timeoutNs, detail::QueueProgress& progress) override;
        std::variant<const detail::SubmissionSync*, RhiError>
        PrepareSubmit(uint32_t index) override;
        void Submitted(uint32_t index, uint64_t value) override;
        detail::RecordReturnCommands GetReturnRecorder() const override;
        detail::NativePresentResult Present(uint32_t index, detail::QueueProgress& progress,
                                            detail::SubmitState& disposition) override;
        std::variant<RebuildStatus, RhiError> Rebuild(Extent2D extent,
                                                      detail::QueueProgress& progress) override;
        std::optional<RhiError> DrainPresentation(detail::QueueProgress& progress) override;

        struct Generation
        {
            uint64_t number;
            std::unique_ptr<vulkan::SwapchainGeneration> native;
        };

        // The presentation engine signals both objects of one acquire. Each returns to the pool
        // on its own condition: the semaphore once the submission that waited for it has
        // completed, the fence once it has signaled.
        struct AcquireSync
        {
            VkSemaphore semaphore = VK_NULL_HANDLE;
            VkFence fence = VK_NULL_HANDLE;
            // The timeline value of the submission that waited for the semaphore, or zero.
            uint64_t consumer = 0;
            bool semaphoreBusy = false;
            bool fenceBusy = false;
            // Base WSI: once the fence signals, the previous present of the acquired image has
            // finished, and so has every earlier present on the queue. Generations older than
            // this number can then be released.
            uint64_t proves = 0;
        };

        [[nodiscard]] std::optional<RhiError> WaitForPresentation(detail::QueueProgress& progress,
                                                                  const char* context);
        [[nodiscard]] Generation& Current() { return generations.back(); }
        [[nodiscard]] std::optional<RhiError> AddGeneration(const SwapchainSupport& support,
                                                            Extent2D extent);
        void RetireCurrent();
        void Release(size_t index, const char* reason);
        void ReleaseOlderThan(uint64_t generation, const char* reason);
        // Collection consumes only previously confirmed queue progress.
        [[nodiscard]] std::optional<RhiError> Collect(uint64_t completed);
        void FreeConsumedSemaphores(uint64_t completed);
        [[nodiscard]] std::optional<size_t> FindFreeSync() const;
        [[nodiscard]] std::variant<size_t, RhiError> TakeSync(detail::QueueProgress& progress);

        Device& owner;
        Surface& surface;
        const PresentConfig present;
        const bool presentFences;
        // Oldest first. The last one is current while currentUsable is set.
        std::vector<Generation> generations;
        bool currentUsable = false;
        uint64_t nextGeneration = 1;
        SwapchainInfo info{};
        std::vector<AcquireSync> syncs;
        size_t activeSync = 0;
        SwapchainSync submissionSync;
    };
}
