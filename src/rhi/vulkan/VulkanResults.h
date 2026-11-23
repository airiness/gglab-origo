#pragma once

#include "../Backend.h"

#include <vulkan/vulkan_core.h>

namespace origo::rhi::vulkan
{
    [[nodiscard]] RhiError Error(const char* operation, const char* message, VkResult result,
                                 bool executionUnknown = false);

    [[nodiscard]] std::variant<std::monostate, detail::NativeNotEnqueued, RhiError>
    ClassifySubmit(VkResult result, const char* context);

    [[nodiscard]] std::variant<CompletionStatus, RhiError>
    ClassifyTimelineWait(VkResult result, const char* context);
    [[nodiscard]] RhiError DescribeTimelineWaitTimeout(const char* context);

    // Even an out-of-date or lost surface has a queued present semaphore wait.
    [[nodiscard]] bool IsPresentEnqueued(VkResult result);
    [[nodiscard]] std::variant<PresentStatus, detail::NativeNotEnqueued, detail::NativePresentError,
                               RhiError>
    ClassifyPresent(VkResult result);
}
