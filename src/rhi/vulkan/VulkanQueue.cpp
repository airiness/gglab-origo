#include "VulkanQueue.h"

#include "VulkanCommandList.h"
#include "VulkanDevice.h"
#include "VulkanResults.h"

namespace origo::rhi::vulkan
{
    std::variant<uint64_t, RhiError> GraphicsQueue::Query()
    {
        uint64_t value = 0;
        const auto result = vkGetSemaphoreCounterValue(owner.device, timeline, &value);
        if (result != VK_SUCCESS)
        {
            return Error("vkGetSemaphoreCounterValue", "graphics timeline", result);
        }
        return value;
    }

    std::variant<CompletionStatus, RhiError> GraphicsQueue::Wait(uint64_t value, uint64_t timeoutNs,
                                                                 const char* context,
                                                                 RhiErrorKind& failureKind)
    {
        VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wait.semaphoreCount = 1;
        wait.pSemaphores = &timeline;
        wait.pValues = &value;
        const auto result = vkWaitSemaphores(owner.device, &wait, timeoutNs);
        if (result == VK_ERROR_DEVICE_LOST)
        {
            failureKind = RhiErrorKind::DeviceLost;
        }
        return ClassifyTimelineWait(result, context);
    }

    RhiError GraphicsQueue::DescribeTimeout(const char* context) const
    {
        return DescribeTimelineWaitTimeout(context);
    }

    void GraphicsQueue::Submit(detail::CommandStorage& storage, uint64_t value,
                               [[maybe_unused]] const detail::SubmissionSync* sync,
                               const char* context, detail::NativeSubmission& submission)
    {
        VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        command.commandBuffer = static_cast<GraphicsCommands&>(storage).commands;
        VkSemaphoreSubmitInfo signals[] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO},
                                           {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}};
        signals[0].semaphore = timeline;
        signals[0].value = value;
        signals[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        submit.commandBufferInfoCount = 1;
        submit.pCommandBufferInfos = &command;
        submit.signalSemaphoreInfoCount = 1;
        submit.pSignalSemaphoreInfos = signals;
#if ORIGO_RHI_HAS_PRESENTATION
        VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        if (const auto* present = static_cast<const SwapchainSync*>(sync))
        {
            wait.semaphore = present->acquired;
            wait.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            submit.waitSemaphoreInfoCount = 1;
            submit.pWaitSemaphoreInfos = &wait;
            signals[1].semaphore = present->ready;
            signals[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            submit.signalSemaphoreInfoCount = 2;
        }
#endif
        ClassifySubmit(vkQueueSubmit2(queue, 1, &submit, VK_NULL_HANDLE), context, submission);
    }
}
