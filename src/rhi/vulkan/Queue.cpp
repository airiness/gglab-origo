#include "VulkanDevice.h"

#include "VulkanGraphics.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        bool IsDefinitelyNotEnqueued(VkResult result)
        {
            return result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }

    void Queue::State::Batch::Use(const std::shared_ptr<vulkan::ResourceUse>& resource)
    {
        if (std::ranges::find(uses, resource) == uses.end())
        {
            uses.push_back(resource);
        }
    }

    bool Queue::State::Batch::Uses(const vulkan::ResourceUse* resource) const
    {
        return std::ranges::any_of(uses,
                                   [resource](const auto& use) { return use.get() == resource; });
    }

    Queue::State::~State()
    {
        // Release native command storage before releasing the last references to its resources.
        if (!owner.retainNative && owner.device)
        {
            for (const auto& storage : storages)
            {
                vkDestroyCommandPool(owner.device, storage.pool, nullptr);
            }
            vkDestroySemaphore(owner.device, timeline, nullptr);
        }
    }

    std::variant<size_t, RhiError> Queue::State::AcquireStorage()
    {
        for (size_t index = 0; index < storages.size(); ++index)
        {
            const auto& storage = storages[index];
            if (storage.lastSubmission <= completed)
            {
                const auto result = vkResetCommandPool(owner.device, storage.pool, 0);
                if (result != VK_SUCCESS)
                {
                    return owner.Error("vkResetCommandPool", "graphics command storage", result);
                }
                return index;
            }
        }

        auto& storage = storages.emplace_back();
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.queueFamilyIndex = familyIndex;
        auto result = vkCreateCommandPool(owner.device, &pool, nullptr, &storage.pool);
        if (result != VK_SUCCESS)
        {
            storages.pop_back();
            return owner.Error("vkCreateCommandPool", "graphics command storage", result);
        }
        VkCommandBufferAllocateInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commands.commandPool = storage.pool;
        commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commands.commandBufferCount = 1;
        result = vkAllocateCommandBuffers(owner.device, &commands, &storage.commands);
        if (result != VK_SUCCESS)
        {
            vkDestroyCommandPool(owner.device, storage.pool, nullptr);
            storages.pop_back();
            return owner.Error("vkAllocateCommandBuffers", "graphics command storage", result);
        }
        return storages.size() - 1;
    }

    void Queue::State::CompleteThrough(uint64_t value)
    {
        completed = std::max(completed, value);
        while (!batches.empty() && batches.front().value <= completed)
        {
            batches.pop_front();
        }
    }

    std::optional<RhiError> Queue::State::Poll()
    {
        uint64_t value = 0;
        const auto result = vkGetSemaphoreCounterValue(owner.device, timeline, &value);
        if (result != VK_SUCCESS)
        {
            return owner.Error("vkGetSemaphoreCounterValue", "graphics timeline", result);
        }
        CompleteThrough(value);
        return {};
    }

    std::variant<CompletionStatus, RhiError> Queue::State::Wait(uint64_t value, uint64_t timeoutNs)
    {
        if (value <= completed)
        {
            return CompletionStatus::Completed;
        }
        const auto result = vulkan::WaitForGraphics(owner.device, timeline, value, timeoutNs);
        if (result == VK_TIMEOUT)
        {
            return CompletionStatus::Timeout;
        }
        if (result != VK_SUCCESS)
        {
            return owner.Error("vkWaitSemaphores", "graphics timeline", result);
        }
        CompleteThrough(value);
        return CompletionStatus::Completed;
    }

    VkCommandBuffer Queue::State::Commands() const
    {
        return storages[batches.back().storage].commands;
    }

    void Queue::State::Settle(bool enqueued)
    {
        auto& batch = batches.back();
        for (auto* buffer : batch.readbacks)
        {
            if (enqueued)
            {
                buffer->latestCopy->completion = batch.value;
            }
            else
            {
                buffer->latestCopy.reset();
            }
        }
        batch.readbacks.clear();
        pending = false;
        if (!enqueued)
        {
            // The batch never runs. Earlier submissions keep their own resource references.
            batches.pop_back();
            return;
        }
        storages[batch.storage].lastSubmission = batch.value;
        for (const auto& resource : batch.uses)
        {
            resource->lastSubmittedUse = batch.value;
        }
        submitted = batch.value;
    }

    void Queue::State::Quarantine()
    {
        // Keep the command storage and every resource reference until device teardown. The
        // abandoned value must never become a public completion point.
        pending = false;
    }

    Queue::Queue(std::unique_ptr<State> state) : m_State(std::move(state))
    {
    }
    Queue::~Queue() = default;

    std::variant<CommandList, RhiError> Queue::Begin()
    {
        auto& state = *m_State;
        state.owner.CheckThread();
        if (state.owner.fault)
        {
            return *state.owner.fault;
        }
        if (state.pending)
        {
            return vulkan::UsageError("begin command list",
                                      "the queue already has a pending batch");
        }
        if (state.submitted == std::numeric_limits<uint64_t>::max())
        {
            return vulkan::UsageError("begin command list", "the queue timeline is exhausted");
        }
        if (state.submitted > state.completed)
        {
            if (auto error = state.Poll())
            {
                return std::move(*error);
            }
        }
        auto storage = state.AcquireStorage();
        if (auto* error = std::get_if<RhiError>(&storage))
        {
            return std::move(*error);
        }
        const size_t index = std::get<size_t>(storage);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        const auto result = vkBeginCommandBuffer(state.storages[index].commands, &begin);
        if (result != VK_SUCCESS)
        {
            return state.owner.Error("vkBeginCommandBuffer", "graphics command list", result);
        }
        state.batches.push_back({state.submitted + 1, index});
        state.pending = true;
        return CommandList(*this);
    }

    std::variant<SyncPoint, NotEnqueued, RhiError> Queue::Submit(CommandList&& list)
    {
        auto& state = *m_State;
        state.owner.CheckThread();
        if (state.owner.fault)
        {
            return *state.owner.fault;
        }
        if (list.m_Queue != this)
        {
            return vulkan::UsageError("submit", "the list is not this queue's pending batch");
        }
        auto& batch = state.batches.back();
        if (batch.rendering || batch.recording == State::Recording::Invalid)
        {
            return vulkan::UsageError("submit", "the list cannot be ended in its current state");
        }
        const auto commands = state.Commands();
        if (batch.recording == State::Recording::Open)
        {
            const auto result = vkEndCommandBuffer(commands);
            if (result != VK_SUCCESS)
            {
                batch.recording = State::Recording::Invalid;
                return state.owner.Error("vkEndCommandBuffer", "graphics command list", result);
            }
            batch.recording = State::Recording::Executable;
        }
        const auto result =
            vulkan::SubmitGraphics(state.queue, commands, state.timeline, batch.value);
        if (IsDefinitelyNotEnqueued(result))
        {
            return NotEnqueued{state.owner.Error("vkQueueSubmit2", "graphics command list", result),
                               std::move(list)};
        }
        list.m_Queue = nullptr;
        if (result != VK_SUCCESS)
        {
            state.Quarantine();
            return state.owner.Error("vkQueueSubmit2", "graphics command list", result, true);
        }
        state.Settle(true);
        return SyncPoint(state.id, state.submitted);
    }

    std::variant<std::optional<SyncPoint>, NotEnqueued, RhiError> Queue::Cancel(CommandList&& list)
    {
        auto& state = *m_State;
        state.owner.CheckThread();
        if (list.m_Queue != this)
        {
            return vulkan::UsageError("cancel", "the list is not this queue's pending batch");
        }
        if (state.owner.fault)
        {
            return *state.owner.fault;
        }
        // A cancelled batch never runs, so its resource references and reserved value are released
        // at once. Only retirement that targets the reserved value would need a signal-only
        // submission, and resource uses recorded in a batch never do.
        list.m_Queue = nullptr;
        state.Settle(false);
        return std::nullopt;
    }

    void Queue::Abandon()
    {
        m_State->owner.CheckThread();
        // An abandoned list has no published point. Earlier submissions keep their own
        // references, so discarding the unsubmitted commands is safe even on the error path.
        m_State->Settle(false);
    }

    std::optional<RhiError> Queue::CheckPoint(SyncPoint point)
    {
        m_State->owner.CheckThread();
        if (m_State->owner.fault)
        {
            return *m_State->owner.fault;
        }
        if (point.m_QueueId != m_State->id || !point.GetValue() ||
            point.GetValue() > m_State->submitted)
        {
            return vulkan::UsageError("graphics completion",
                                      "point was not submitted on this queue");
        }
        return {};
    }

    std::variant<CompletionStatus, RhiError> Queue::Query(SyncPoint point)
    {
        if (auto error = CheckPoint(point))
        {
            return std::move(*error);
        }
        if (point.GetValue() > m_State->completed)
        {
            if (auto error = m_State->Poll())
            {
                return std::move(*error);
            }
        }
        return point.GetValue() <= m_State->completed ? CompletionStatus::Completed
                                                      : CompletionStatus::Pending;
    }

    std::variant<CompletionStatus, RhiError> Queue::Wait(SyncPoint point, uint64_t timeoutNs)
    {
        if (auto error = CheckPoint(point))
        {
            return std::move(*error);
        }
        return m_State->Wait(point.GetValue(), timeoutNs);
    }
}
