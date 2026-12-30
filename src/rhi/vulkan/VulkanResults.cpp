#include "VulkanResults.h"

namespace origo::rhi::vulkan
{
    namespace
    {
        constexpr const char* kTimelineWaitOperation = "vkWaitSemaphores";

        // These results guarantee no state change for both queue submit and queue present.
        bool IsDefinitelyNotEnqueued(VkResult result)
        {
            return result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }

    RhiError Error(const char* operation, const char* message, VkResult result,
                   bool executionUnknown)
    {
        if (result == VK_ERROR_DEVICE_LOST)
        {
            return {operation, message, Code(result), RhiErrorKind::DeviceLost};
        }
        return {operation, message, Code(result),
                executionUnknown ? RhiErrorKind::ExecutionUnknown : RhiErrorKind::Backend};
    }

    void ClassifySubmit(VkResult result, const char* context, detail::NativeSubmission& submission)
    {
        if (result == VK_SUCCESS)
        {
            submission.state = detail::SubmitState::Enqueued;
            return;
        }
        const bool rejected = IsDefinitelyNotEnqueued(result);
        submission.state = rejected                         ? detail::SubmitState::NotEnqueued
                           : result == VK_ERROR_DEVICE_LOST ? detail::SubmitState::DeviceLost
                                                            : detail::SubmitState::ExecutionUnknown;
        submission.error = Error("vkQueueSubmit2", context, result, !rejected);
    }

    std::variant<CompletionStatus, RhiError> ClassifyTimelineWait(VkResult result,
                                                                  const char* context)
    {
        if (result == VK_TIMEOUT)
        {
            return CompletionStatus::Timeout;
        }
        if (result != VK_SUCCESS)
        {
            return Error(kTimelineWaitOperation, context, result);
        }
        return CompletionStatus::Completed;
    }

    RhiError DescribeTimelineWaitTimeout(const char* context)
    {
        return Error(kTimelineWaitOperation, context, VK_TIMEOUT);
    }

    bool IsPresentEnqueued(VkResult result)
    {
        return result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR ||
               result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR;
    }

    detail::NativePresentResult ClassifyPresent(VkResult result, detail::SubmitState& disposition)
    {
        constexpr const char* operation = "vkQueuePresentKHR";
        constexpr const char* context = "swapchain present";
        if (IsDefinitelyNotEnqueued(result))
        {
            disposition = detail::SubmitState::NotEnqueued;
            return detail::NativeNotEnqueued{Error(operation, context, result)};
        }
        disposition = IsPresentEnqueued(result)        ? detail::SubmitState::Enqueued
                      : result == VK_ERROR_DEVICE_LOST ? detail::SubmitState::DeviceLost
                                                       : detail::SubmitState::ExecutionUnknown;
        switch (result)
        {
        case VK_SUCCESS:
            return PresentStatus::Presented;
        case VK_SUBOPTIMAL_KHR:
            return PresentStatus::Suboptimal;
        case VK_ERROR_OUT_OF_DATE_KHR:
            return PresentStatus::OutOfDate;
        default:
            // A lost surface still returned the image.
            const bool returned = disposition == detail::SubmitState::Enqueued;
            return detail::NativePresentError{Error(operation, context, result, !returned),
                                              returned};
        }
    }
}
