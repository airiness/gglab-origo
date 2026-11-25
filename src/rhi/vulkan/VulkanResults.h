#pragma once

#include "Backend.h"

#include <vulkan/vulkan_core.h>

#include <string>

namespace origo::rhi::vulkan
{
    [[nodiscard]] inline BackendCode Code(VkResult result)
    {
        const auto value = static_cast<int32_t>(result);
        return {"VkResult", value, "VkResult " + std::to_string(value)};
    }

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
