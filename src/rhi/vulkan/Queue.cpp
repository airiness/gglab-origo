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
                                                                 detail::WaitKind kind,
                                                                 const char* context)
    {
        const auto operation = kind == detail::WaitKind::Shutdown
                                   ? FaultOperation::ShutdownTimelineWait
                                   : FaultOperation::TimelineWait;
        auto result = owner.Simulate(operation, "vkWaitSemaphores", context, value);
        if (!result)
        {
            result = WaitForGraphics(owner.device, timeline, value, timeoutNs);
        }
        if (*result == VK_TIMEOUT)
        {
            return CompletionStatus::Timeout;
        }
        if (*result != VK_SUCCESS)
        {
            return Error("vkWaitSemaphores", context, *result);
        }
        return CompletionStatus::Completed;
    }

    RhiError GraphicsQueue::DescribeTimeout(const char* context) const
    {
        return Error("vkWaitSemaphores", context, VK_TIMEOUT);
    }

    std::variant<std::monostate, detail::NativeNotEnqueued, RhiError>
    GraphicsQueue::Submit(detail::CommandStorage& storage, uint64_t value,
                          const detail::SubmissionSync* sync, const char* context)
    {
        auto result = owner.Simulate(FaultOperation::Submit, "vkQueueSubmit2", context, value);
        if (!result)
        {
            const auto commands = static_cast<GraphicsCommands&>(storage).commands;
            const auto present =
                sync ? std::make_optional(static_cast<const SwapchainSync*>(sync)->native)
                     : std::nullopt;
            result = SubmitGraphics(queue, commands, timeline, value, present);
        }
        if (IsDefinitelyNotEnqueued(*result))
        {
            return detail::NativeNotEnqueued{Error("vkQueueSubmit2", context, *result)};
        }
        if (*result != VK_SUCCESS)
        {
            return Error("vkQueueSubmit2", context, *result, true);
        }
        return std::monostate{};
    }
}
