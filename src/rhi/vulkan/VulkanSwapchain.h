#pragma once

#include <origo/rhi/Swapchain.h>

#include "SwapchainGeneration.h"
#include "VulkanDevice.h"

#include <memory>
#include <optional>
#include <variant>
#include <vector>

namespace origo::rhi
{
    struct Swapchain::State
    {
        struct Generation
        {
            uint64_t number;
            std::unique_ptr<vulkan::SwapchainGeneration> native;
            // Borrowed views of the native images, in image order.
            std::vector<Texture> textures;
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
            size_t sync;
            Stage stage = Stage::Acquired;
            // The submitted point once the image is presentable.
            uint64_t point = 0;
            // A token still names the image.
            bool held = true;
        };

        State(Device::State& device, Queue& presentQueue, Surface::State& target, PresentMode mode);
        ~State();

        [[nodiscard]] bool Holds(uint64_t acquisitionId, Stage stage) const;
        [[nodiscard]] std::optional<RhiError> CheckToken(const State* owner, uint64_t acquisitionId,
                                                         Stage stage, const char* operation) const;
        [[nodiscard]] Generation& Current() { return generations.back(); }
        [[nodiscard]] vulkan::ResourceUse* Target();
        [[nodiscard]] std::optional<RhiError> AddGeneration(const vulkan::SwapchainSupport& support,
                                                            Extent2D extent);
        void RetireCurrent();
        void Release(size_t index, const char* reason);
        void ReleaseOlderThan(uint64_t generation, const char* reason);
        // Recycles acquire objects and releases the old generations whose presents finished.
        // It reads only completion the queue already knows, so it never advances the timeline
        // that later waits observe.
        [[nodiscard]] std::optional<RhiError> Collect();
        void FreeConsumedSemaphores();
        [[nodiscard]] std::optional<size_t> FindFreeSync() const;
        // Polls the timeline only before growing the pool.
        [[nodiscard]] std::variant<size_t, RhiError> TakeSync();
        // Readies the outstanding image's present objects for a submission that writes it.
        [[nodiscard]] std::variant<vulkan::PresentSync, RhiError> PrepareSubmission();
        // Records a submission that consumed the acquire and made the image presentable.
        [[nodiscard]] PresentableImage Submitted(uint64_t value);
        // A failed submission consumed the token. The image stays outstanding.
        void Lose();
        [[nodiscard]] std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
        Return(AcquiredImage& image, CommandList& list);
        // Waits for submitted work, acquires and presents. A failed wait clears `drained`, so
        // teardown waits again with real results. An execution-unknown fault is returned without
        // waiting and retains the native objects.
        [[nodiscard]] std::optional<RhiError> Drain();
        [[nodiscard]] RhiError DescribeShutdown(RhiError error) const;

        Device::State& owner;
        Queue& presentQueue;
        Queue::State& queue;
        vulkan::Borrowed<Surface::State> surface;
        PresentMode presentMode;
        VkPresentModeKHR nativeMode;
        bool presentFences;
        // Oldest first. The last one is current while `currentUsable` is set.
        std::vector<Generation> generations;
        // A failed rebuild retires the current native swapchain.
        bool currentUsable = false;
        uint64_t nextGeneration = 1;
        // Describes the latest generation, which a failed rebuild may already have released.
        SwapchainInfo info{};
        std::vector<AcquireSync> syncs;
        std::optional<Outstanding> outstanding;
        // Set until a generation exists, and after a drain that settled every native object.
        bool drained = true;
        // Unconfirmed GPU or presentation work may still use the native objects.
        bool retain = false;
    };
}
