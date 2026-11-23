#include "VulkanDevice.h"

namespace origo::rhi::vulkan
{
    GraphicsCommands::~GraphicsCommands()
    {
        if (pool && !owner.retainNative)
        {
            vkDestroyCommandPool(owner.device, pool, nullptr);
        }
    }

    std::optional<RhiError> GraphicsCommands::Reset()
    {
        if (const auto result = vkResetCommandPool(owner.device, pool, 0); result != VK_SUCCESS)
        {
            return Error("vkResetCommandPool", "graphics command storage", result);
        }
        return {};
    }

    std::optional<RhiError> GraphicsCommands::Begin()
    {
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (const auto result = vkBeginCommandBuffer(commands, &begin); result != VK_SUCCESS)
        {
            return Error("vkBeginCommandBuffer", "graphics command list", result);
        }
        return {};
    }

    std::optional<RhiError> GraphicsCommands::End()
    {
        if (const auto result = vkEndCommandBuffer(commands); result != VK_SUCCESS)
        {
            return Error("vkEndCommandBuffer", "graphics command list", result);
        }
        return {};
    }

    std::variant<std::unique_ptr<detail::CommandStorage>, RhiError> GraphicsQueue::CreateStorage()
    {
        auto storage = std::make_unique<GraphicsCommands>(owner);
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.queueFamilyIndex = familyIndex;
        auto result = vkCreateCommandPool(owner.device, &pool, nullptr, &storage->pool);
        if (result != VK_SUCCESS)
        {
            storage->pool = VK_NULL_HANDLE;
            return Error("vkCreateCommandPool", "graphics command storage", result);
        }
        VkCommandBufferAllocateInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commands.commandPool = storage->pool;
        commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commands.commandBufferCount = 1;
        result = vkAllocateCommandBuffers(owner.device, &commands, &storage->commands);
        if (result != VK_SUCCESS)
        {
            return Error("vkAllocateCommandBuffers", "graphics command storage", result);
        }
        return storage;
    }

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
                                                                 const char* context)
    {
        VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wait.semaphoreCount = 1;
        wait.pSemaphores = &timeline;
        wait.pValues = &value;
        return ClassifyTimelineWait(vkWaitSemaphores(owner.device, &wait, timeoutNs), context);
    }

    RhiError GraphicsQueue::DescribeTimeout(const char* context) const
    {
        return DescribeTimelineWaitTimeout(context);
    }

    std::variant<std::monostate, detail::NativeNotEnqueued, RhiError>
    GraphicsQueue::Submit(detail::CommandStorage& storage, uint64_t value,
                          const detail::SubmissionSync* sync, const char* context)
    {
        VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        command.commandBuffer = static_cast<GraphicsCommands&>(storage).commands;
        VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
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
        return ClassifySubmit(vkQueueSubmit2(queue, 1, &submit, VK_NULL_HANDLE), context);
    }
}
