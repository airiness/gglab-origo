#pragma once

#include "Backend.h"

#include <vulkan/vulkan_core.h>

namespace origo::rhi::vulkan
{
    struct Device;

#if ORIGO_RHI_HAS_PRESENTATION
    // A submission that renders to a swapchain image waits for its acquisition and signals that
    // the image is ready to present.
    struct SwapchainSync final : detail::SubmissionSync
    {
        VkSemaphore acquired = VK_NULL_HANDLE;
        VkSemaphore ready = VK_NULL_HANDLE;
    };
#endif

    struct GraphicsQueue final : detail::QueueBackend
    {
        explicit GraphicsQueue(Device& owner) : owner(owner) {}

        std::variant<std::unique_ptr<detail::CommandStorage>, RhiError> CreateStorage() override;
        std::variant<uint64_t, RhiError> Query() override;
        std::variant<TimestampCapabilities, RhiError> TimestampClock() override;
        detail::TimestampPageResult CreateTimestampPage(uint32_t capacity) override;
        std::variant<CompletionStatus, RhiError> Wait(uint64_t value, uint64_t timeoutNs,
                                                      const char* context,
                                                      RhiErrorKind& failureKind) override;
        RhiError DescribeTimeout(const char* context) const override;
        void Submit(detail::CommandStorage& commands, uint64_t value,
                    const detail::SubmissionSync* sync, const char* context,
                    detail::NativeSubmission& submission) override;

        Device& owner;
        VkQueue queue = VK_NULL_HANDLE;
        VkSemaphore timeline = VK_NULL_HANDLE;
        uint32_t familyIndex = 0;
    };
}
