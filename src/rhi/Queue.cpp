#include "RhiImpl.h"

#include <algorithm>
#include <format>
#include <utility>

namespace origo::rhi
{
    void Queue::Impl::Batch::Use(const std::shared_ptr<detail::ResourceUse>& resource)
    {
        if (std::ranges::find(uses, resource) == uses.end())
        {
            uses.push_back(resource);
        }
    }

    bool Queue::Impl::Batch::Uses(const detail::ResourceUse* resource) const
    {
        return std::ranges::any_of(uses,
                                   [resource](const auto& use) { return use.get() == resource; });
    }

    Queue::Impl::~Impl()
    {
        // Recorded commands are released before the last references to their resources.
        storages.clear();
    }

    std::variant<size_t, RhiError> Queue::Impl::AcquireStorage()
    {
        size_t available = storages.size();
        for (size_t index = 0; index < storages.size(); ++index)
        {
            auto& storage = storages[index];
            if (!storage.backend)
            {
                available = index;
                break;
            }
            if (storage.lastSubmission <= completed)
            {
                if (auto error = storage.backend->Reset())
                {
                    storage.backend.reset();
                    return owner.RememberFault(std::move(*error));
                }
                return index;
            }
        }
        auto created = backend.CreateStorage();
        if (auto* error = std::get_if<RhiError>(&created))
        {
            return owner.RememberFault(std::move(*error));
        }
        Storage storage{std::get<std::unique_ptr<detail::CommandStorage>>(std::move(created))};
        if (available == storages.size())
        {
            storages.push_back(std::move(storage));
        }
        else
        {
            storages[available] = std::move(storage);
        }
        return available;
    }

    void Queue::Impl::CompleteThrough(uint64_t value)
    {
        completed = std::max(completed, value);
        while (!batches.empty() && batches.front().value <= completed)
        {
            batches.pop_front();
        }
    }

    void Queue::Impl::ReleaseCompletedStorage()
    {
        const size_t recording = pending ? batches.back().storage : storages.size();
        for (size_t index = 0; index < storages.size(); ++index)
        {
            auto& storage = storages[index];
            if (index != recording && storage.lastSubmission <= completed)
            {
                storage.backend.reset();
            }
        }
    }

    std::optional<RhiError> Queue::Impl::Poll()
    {
        auto value = backend.Query();
        if (auto* error = std::get_if<RhiError>(&value))
        {
            return owner.RememberFault(std::move(*error));
        }
        CompleteThrough(std::get<uint64_t>(value));
        return {};
    }

    std::variant<CompletionStatus, RhiError> Queue::Impl::Wait(uint64_t value, uint64_t timeoutNs)
    {
        if (value <= completed)
        {
            return CompletionStatus::Completed;
        }
        return WaitNative(value, timeoutNs, detail::WaitKind::Work, "graphics timeline");
    }

    std::variant<CompletionStatus, RhiError> Queue::Impl::WaitNative(uint64_t value,
                                                                     uint64_t timeoutNs,
                                                                     detail::WaitKind kind,
                                                                     const char* context)
    {
        auto result = backend.Wait(value, timeoutNs, kind, context);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return owner.RememberFault(std::move(*error));
        }
        if (std::get<CompletionStatus>(result) == CompletionStatus::Completed)
        {
            CompleteThrough(value);
        }
        return result;
    }

    detail::CommandStorage& Queue::Impl::Commands() const
    {
        return *storages[batches.back().storage].backend;
    }

    std::optional<RhiError> Queue::Impl::RestartBatch()
    {
        auto& batch = batches.back();
        for (auto* buffer : batch.readbacks)
        {
            buffer->latestCopy.reset();
        }
        batch.readbacks.clear();
        // The discarded commands never run. Earlier submissions keep their own references.
        batch.uses.clear();
        batch.swapchainTarget = nullptr;
        batch.swapchainLayout.reset();
        batch.rendering = false;
        batch.recording = Recording::Invalid;
        auto& storage = Commands();
        if (auto error = storage.Reset())
        {
            return owner.RememberFault(std::move(*error));
        }
        if (auto error = storage.Begin())
        {
            return owner.RememberFault(std::move(*error));
        }
        batch.recording = Recording::Open;
        return {};
    }

    Queue::Impl::SubmitOutcome Queue::Impl::SubmitPending(const detail::SubmissionSync* present,
                                                          const char* context, RhiError& error)
    {
        auto& batch = batches.back();
        auto& commands = Commands();
        if (batch.recording == Recording::Open)
        {
            if (auto failed = commands.End())
            {
                batch.recording = Recording::Invalid;
                error = owner.RememberFault(std::move(*failed));
                return SubmitOutcome::Unfinished;
            }
            batch.recording = Recording::Executable;
        }
        auto result = backend.Submit(commands, batch.value, present, context);
        if (auto* failed = std::get_if<detail::NativeNotEnqueued>(&result))
        {
            error = std::move(failed->error);
            return SubmitOutcome::NotEnqueued;
        }
        if (auto* failed = std::get_if<RhiError>(&result))
        {
            Quarantine();
            error = owner.RememberFault(std::move(*failed));
            return SubmitOutcome::Lost;
        }
        Settle(true);
        return SubmitOutcome::Enqueued;
    }

    void Queue::Impl::Settle(bool enqueued)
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
            // The batch never runs. Earlier submissions keep their own resource references. The
            // native commands are discarded before the batch releases the resources they name,
            // and a storage that cannot be reset leaves the pool.
            auto& storage = storages[batch.storage].backend;
            if (batch.recording == Recording::Invalid)
            {
                storage.reset();
            }
            else if (auto error = storage->Reset())
            {
                storage.reset();
                static_cast<void>(owner.RememberFault(std::move(*error)));
            }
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

    void Queue::Impl::Quarantine()
    {
        // Keep the command storage and every resource reference until device teardown. The
        // abandoned value must never become a public completion point.
        pending = false;
    }

    RhiError Queue::Impl::DescribeCompletion(RhiError error) const
    {
        error.message += std::format("; last submitted timeline {}, last confirmed timeline {}",
                                     submitted, completed);
        return error;
    }

    Queue::Queue(std::unique_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
    }
    Queue::~Queue() = default;

    std::variant<CommandList, RhiError> Queue::Begin()
    {
        auto& impl = *m_Impl;
        impl.owner.CheckThread();
        if (impl.owner.fault)
        {
            return *impl.owner.fault;
        }
        if (impl.pending)
        {
            return detail::UsageError("begin command list",
                                      "the queue already has a pending batch");
        }
        if (impl.submitted == impl.backend.MaxSignalValue())
        {
            return detail::UsageError("begin command list", "the queue timeline is exhausted");
        }
        if (impl.submitted > impl.completed)
        {
            if (auto error = impl.Poll())
            {
                return std::move(*error);
            }
        }
        auto storage = impl.AcquireStorage();
        if (auto* error = std::get_if<RhiError>(&storage))
        {
            return std::move(*error);
        }
        const size_t index = std::get<size_t>(storage);
        if (auto error = impl.storages[index].backend->Begin())
        {
            impl.storages[index].backend.reset();
            return impl.owner.RememberFault(std::move(*error));
        }
        impl.batches.push_back({impl.submitted + 1, index});
        impl.pending = true;
        return CommandList(*this);
    }

    std::optional<RhiError> Queue::CheckSubmission(const CommandList& list) const
    {
        const auto& impl = *m_Impl;
        impl.owner.CheckThread();
        if (impl.owner.fault)
        {
            return *impl.owner.fault;
        }
        if (list.m_Queue != this)
        {
            return detail::UsageError("submit", "the list is not this queue's pending batch");
        }
        const auto& batch = impl.batches.back();
        if (batch.rendering || batch.recording == Impl::Recording::Invalid)
        {
            return detail::UsageError("submit", "the list cannot be ended in its current state");
        }
        return {};
    }

    std::variant<SyncPoint, NotEnqueued, RhiError> Queue::Submit(CommandList&& list)
    {
        if (auto error = CheckSubmission(list))
        {
            return std::move(*error);
        }
        auto& impl = *m_Impl;
        if (impl.batches.back().swapchainTarget)
        {
            return detail::UsageError(
                "submit", "the batch writes an acquired swapchain image; submit it with the image");
        }
        RhiError error;
        switch (impl.SubmitPending({}, "graphics batch", error))
        {
        case Impl::SubmitOutcome::Enqueued:
            list.m_Queue = nullptr;
            return SyncPoint(impl.id, impl.submitted);
        case Impl::SubmitOutcome::NotEnqueued:
            return NotEnqueued{std::move(error), std::move(list)};
        case Impl::SubmitOutcome::Lost:
            list.m_Queue = nullptr;
            break;
        case Impl::SubmitOutcome::Unfinished:
            break;
        }
        return error;
    }

    std::variant<SubmittedImage, ImageNotEnqueued, RhiError> Queue::Submit(CommandList&& list,
                                                                           AcquiredImage&& image)
    {
        if (auto error = CheckSubmission(list))
        {
            return std::move(*error);
        }
        auto& impl = *m_Impl;
        auto* swapchain = image.m_Owner;
        if (!swapchain || &swapchain->queue != &impl ||
            !swapchain->Holds(image.m_AcquisitionId, Swapchain::Impl::Stage::Acquired))
        {
            return detail::UsageError("submit",
                                      "the image is not an outstanding acquire for this queue");
        }
        const auto* target = swapchain->Target();
        const auto& batch = impl.batches.back();
        if (!batch.swapchainTarget || batch.swapchainTarget != target)
        {
            return detail::UsageError("submit", "the batch must reference the acquired image");
        }
        if (batch.swapchainLayout != ImageLayout::Present)
        {
            return detail::UsageError("submit",
                                      "the batch must leave the acquired image in Present");
        }
        auto sync = swapchain->PrepareSubmission();
        if (auto* error = std::get_if<RhiError>(&sync))
        {
            return std::move(*error);
        }
        RhiError error;
        switch (impl.SubmitPending(std::get<const detail::SubmissionSync*>(sync), "swapchain frame",
                                   error))
        {
        case Impl::SubmitOutcome::Enqueued:
            list.m_Queue = nullptr;
            image.m_Owner = nullptr;
            return SubmittedImage{SyncPoint(impl.id, impl.submitted),
                                  swapchain->Submitted(impl.submitted)};
        case Impl::SubmitOutcome::NotEnqueued:
            return ImageNotEnqueued{std::move(error), std::move(list), std::move(image)};
        case Impl::SubmitOutcome::Lost:
            list.m_Queue = nullptr;
            image.m_Owner = nullptr;
            swapchain->Lose();
            break;
        case Impl::SubmitOutcome::Unfinished:
            break;
        }
        return error;
    }

    std::variant<std::optional<SyncPoint>, NotEnqueued, RhiError> Queue::Cancel(CommandList&& list)
    {
        auto& impl = *m_Impl;
        impl.owner.CheckThread();
        if (list.m_Queue != this)
        {
            return detail::UsageError("cancel", "the list is not this queue's pending batch");
        }
        if (impl.owner.fault)
        {
            return *impl.owner.fault;
        }
        // A cancelled batch never runs, so its resource references and reserved value are released
        // at once. Only retirement that targets the reserved value would need a signal-only
        // submission, and resource uses recorded in a batch never do.
        list.m_Queue = nullptr;
        impl.Settle(false);
        return std::nullopt;
    }

    void Queue::Abandon()
    {
        m_Impl->owner.CheckThread();
        // An abandoned list has no published point. Earlier submissions keep their own
        // references, so discarding the unsubmitted commands is safe even on the error path.
        m_Impl->Settle(false);
    }

    std::optional<RhiError> Queue::CheckPoint(SyncPoint point)
    {
        m_Impl->owner.CheckThread();
        if (m_Impl->owner.fault)
        {
            return *m_Impl->owner.fault;
        }
        if (point.m_QueueId != m_Impl->id || !point.GetValue() ||
            point.GetValue() > m_Impl->submitted)
        {
            return detail::UsageError("graphics completion",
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
        if (point.GetValue() > m_Impl->completed)
        {
            if (auto error = m_Impl->Poll())
            {
                return std::move(*error);
            }
        }
        return point.GetValue() <= m_Impl->completed ? CompletionStatus::Completed
                                                     : CompletionStatus::Pending;
    }

    std::variant<CompletionStatus, RhiError> Queue::Wait(SyncPoint point, uint64_t timeoutNs)
    {
        if (auto error = CheckPoint(point))
        {
            return std::move(*error);
        }
        return m_Impl->Wait(point.GetValue(), timeoutNs);
    }
}
