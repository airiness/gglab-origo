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

    bool Queue::Impl::Batch::Uses(const detail::ResourceUse& resource) const
    {
        return std::ranges::any_of(uses,
                                   [&resource](const auto& use) { return use.get() == &resource; });
    }

    Queue::Impl::~Impl()
    {
        // Recorded commands are released before the last references to their resources.
        m_Storages.clear();
    }

    std::variant<size_t, RhiError> Queue::Impl::AcquireStorage()
    {
        size_t available = m_Storages.size();
        for (size_t index = 0; index < m_Storages.size(); ++index)
        {
            auto& storage = m_Storages[index];
            if (!storage.backend)
            {
                available = index;
                break;
            }
            if (storage.lastSubmission <= m_Completed)
            {
                if (auto error = storage.backend->Reset())
                {
                    storage.backend.reset();
                    return owner.RememberFault(std::move(*error));
                }
                return index;
            }
        }
        auto created = m_Backend.CreateStorage();
        if (auto* error = std::get_if<RhiError>(&created))
        {
            return owner.RememberFault(std::move(*error));
        }
        Storage storage{std::get<std::unique_ptr<detail::CommandStorage>>(std::move(created))};
        if (available == m_Storages.size())
        {
            m_Storages.push_back(std::move(storage));
        }
        else
        {
            m_Storages[available] = std::move(storage);
        }
        return available;
    }

    void Queue::Impl::CompleteThrough(uint64_t value)
    {
        m_Completed = std::max(m_Completed, value);
        while (!m_Batches.empty() && m_Batches.front().value <= m_Completed)
        {
            m_Batches.pop_front();
        }
    }

    void Queue::Impl::ReleaseCompletedStorage()
    {
        const size_t recording = m_Pending ? m_Batches.back().storage : m_Storages.size();
        for (size_t index = 0; index < m_Storages.size(); ++index)
        {
            auto& storage = m_Storages[index];
            if (index != recording && storage.lastSubmission <= m_Completed)
            {
                storage.backend.reset();
            }
        }
    }

    std::optional<RhiError> Queue::Impl::Poll()
    {
        auto value = m_Backend.Query();
        if (auto* error = std::get_if<RhiError>(&value))
        {
            return owner.RememberFault(std::move(*error));
        }
        CompleteThrough(std::get<uint64_t>(value));
        return {};
    }

    std::variant<CompletionStatus, RhiError> Queue::Impl::Wait(uint64_t value, uint64_t timeoutNs)
    {
        if (value <= m_Completed)
        {
            return CompletionStatus::Completed;
        }
        return WaitNative(value, timeoutNs, "graphics timeline");
    }

    std::variant<CompletionStatus, RhiError>
    Queue::Impl::WaitNative(uint64_t value, uint64_t timeoutNs, const char* context)
    {
        auto result = m_Backend.Wait(value, timeoutNs, context);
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

    RhiError Queue::Impl::DescribeTimeout(const char* context) const
    {
        return m_Backend.DescribeTimeout(context);
    }

    bool Queue::Impl::HasPendingUse(const detail::ResourceUse& resource) const
    {
        return m_Pending && m_Batches.back().Uses(resource);
    }

    bool Queue::Impl::HasPendingImage() const
    {
        return m_Pending && m_Batches.back().swapchainTarget;
    }

    bool Queue::Impl::TargetsPendingImage(const detail::ResourceUse& image) const
    {
        return m_Pending && m_Batches.back().swapchainTarget == &image;
    }

    std::optional<ImageLayout>
    Queue::Impl::PendingImageLayout(const detail::ResourceUse& image) const
    {
        return TargetsPendingImage(image) ? m_Batches.back().swapchainLayout : std::nullopt;
    }

    bool Queue::Impl::CanSubmitPending() const
    {
        if (!m_Pending)
        {
            return false;
        }
        const auto& batch = m_Batches.back();
        return !batch.rendering && batch.recording != Recording::Invalid;
    }

    std::optional<RhiError> Queue::Impl::CheckRecording(const char* operation,
                                                        bool insideRendering) const
    {
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        if (!m_Pending || m_Batches.back().recording != Recording::Open ||
            m_Batches.back().rendering != insideRendering)
        {
            return detail::UsageError(operation, "command list is in the wrong recording state");
        }
        return {};
    }

    void Queue::Impl::UseResource(const std::shared_ptr<detail::ResourceUse>& resource)
    {
        m_Batches.back().Use(resource);
    }

    std::optional<RhiError>
    Queue::Impl::UseSwapchainImage(const std::shared_ptr<detail::ResourceUse>& image,
                                   const char* operation)
    {
        auto& batch = m_Batches.back();
        if (batch.swapchainTarget && batch.swapchainTarget != image.get())
        {
            return detail::UsageError(operation,
                                      "the batch already writes another swapchain image");
        }
        batch.swapchainTarget = image.get();
        batch.Use(image);
        return {};
    }

    detail::CommandStorage& Queue::Impl::Commands() const
    {
        return *m_Storages[m_Batches.back().storage].backend;
    }

    void Queue::Impl::RecordTextureBarrier(detail::TextureBackend& texture,
                                           const detail::ResourceUse& use,
                                           const TextureTransition& transition)
    {
        Commands().Barrier(texture, transition);
        if (transition.before != transition.after && TargetsPendingImage(use))
        {
            m_Batches.back().swapchainLayout = transition.after;
        }
    }

    void Queue::Impl::RecordBufferBarrier(const std::shared_ptr<Buffer::Impl>& buffer,
                                          AccessScope source, AccessScope destination)
    {
        auto& batch = m_Batches.back();
        batch.Use(buffer);
        Commands().Barrier(*buffer->backend, source, destination);
        if (source.access == Access::CopyWrite && destination.access == Access::HostRead &&
            std::ranges::find(batch.readbacks, buffer.get()) != batch.readbacks.end())
        {
            buffer->latestCopy->hostReadBarrier = true;
        }
    }

    void Queue::Impl::RecordBeginRendering(detail::TextureBackend& texture, const TextureDesc& desc,
                                           const std::array<float, 4>& color)
    {
        Commands().BeginClear(texture, desc, color);
        m_Batches.back().rendering = true;
    }

    void Queue::Impl::RecordEndRendering()
    {
        Commands().EndClear();
        m_Batches.back().rendering = false;
    }

    uint64_t Queue::Impl::RecordReadbackCopy(const std::shared_ptr<detail::ResourceUse>& sourceUse,
                                             detail::TextureBackend& source,
                                             const TextureDesc& desc,
                                             const std::shared_ptr<Buffer::Impl>& destination,
                                             BufferImageLayout layout, size_t sizeBytes)
    {
        auto& batch = m_Batches.back();
        batch.Use(sourceUse);
        batch.Use(destination);
        if (std::ranges::find(batch.readbacks, destination.get()) == batch.readbacks.end())
        {
            batch.readbacks.push_back(destination.get());
        }
        const auto serial = ++destination->copySerial;
        destination->latestCopy = Buffer::Impl::Copy{desc, layout, sizeBytes, serial};
        Commands().Copy(source, desc, *destination->backend, layout);
        return serial;
    }

    std::optional<RhiError>
    Queue::Impl::RecordImageReturn(const std::shared_ptr<detail::ResourceUse>& image,
                                   detail::TextureBackend& texture, const TextureDesc& desc,
                                   detail::RecordReturnCommands recordReturn)
    {
        if (auto error = RestartBatch())
        {
            return error;
        }
        auto& batch = m_Batches.back();
        batch.Use(image);
        batch.swapchainTarget = image.get();
        recordReturn(Commands(), texture, desc);
        batch.swapchainLayout = ImageLayout::Present;
        return {};
    }

    std::optional<RhiError> Queue::Impl::RestartBatch()
    {
        auto& batch = m_Batches.back();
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
        auto& batch = m_Batches.back();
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
        auto result = m_Backend.Submit(commands, batch.value, present, context);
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
        auto& batch = m_Batches.back();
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
        m_Pending = false;
        if (!enqueued)
        {
            // The batch never runs. Earlier submissions keep their own resource references. The
            // native commands are discarded before the batch releases the resources they name,
            // and a storage that cannot be reset leaves the pool.
            auto& storage = m_Storages[batch.storage].backend;
            if (batch.recording == Recording::Invalid)
            {
                storage.reset();
            }
            else if (auto error = storage->Reset())
            {
                storage.reset();
                static_cast<void>(owner.RememberFault(std::move(*error)));
            }
            m_Batches.pop_back();
            return;
        }
        m_Storages[batch.storage].lastSubmission = batch.value;
        for (const auto& resource : batch.uses)
        {
            resource->lastSubmittedUse = batch.value;
        }
        m_Submitted = batch.value;
    }

    void Queue::Impl::Quarantine()
    {
        // Keep the command storage and every resource reference until device teardown. The
        // abandoned value must never become a public completion point.
        m_Pending = false;
    }

    RhiError Queue::Impl::DescribeCompletion(RhiError error) const
    {
        error.message += std::format("; last submitted timeline {}, last confirmed timeline {}",
                                     m_Submitted, m_Completed);
        return error;
    }

    std::optional<RhiError> Queue::Impl::BeginBatch()
    {
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        if (m_Pending)
        {
            return detail::UsageError("begin command list",
                                      "the queue already has a pending batch");
        }
        if (m_Submitted == m_Backend.MaxSignalValue())
        {
            return detail::UsageError("begin command list", "the queue timeline is exhausted");
        }
        if (m_Submitted > m_Completed)
        {
            if (auto error = Poll())
            {
                return error;
            }
        }
        auto storage = AcquireStorage();
        if (auto* error = std::get_if<RhiError>(&storage))
        {
            return std::move(*error);
        }
        const size_t index = std::get<size_t>(storage);
        if (auto error = m_Storages[index].backend->Begin())
        {
            m_Storages[index].backend.reset();
            return owner.RememberFault(std::move(*error));
        }
        m_Batches.push_back({m_Submitted + 1, index});
        m_Pending = true;
        return {};
    }

    Queue::Queue(std::unique_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
    }
    Queue::~Queue() = default;

    std::variant<CommandList, RhiError> Queue::Begin()
    {
        if (auto error = m_Impl->BeginBatch())
        {
            return std::move(*error);
        }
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
        if (!impl.CanSubmitPending())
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
        if (impl.HasPendingImage())
        {
            return detail::UsageError(
                "submit", "the batch writes an acquired swapchain image; submit it with the image");
        }
        RhiError error;
        switch (impl.SubmitPending({}, "graphics batch", error))
        {
        case Impl::SubmitOutcome::Enqueued:
            list.m_Queue = nullptr;
            return SyncPoint(impl.GetId(), impl.LastSubmitted());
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
        const auto& target = swapchain->Target();
        if (!impl.TargetsPendingImage(target))
        {
            return detail::UsageError("submit", "the batch must reference the acquired image");
        }
        if (impl.PendingImageLayout(target) != ImageLayout::Present)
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
            return SubmittedImage{SyncPoint(impl.GetId(), impl.LastSubmitted()),
                                  swapchain->Submitted(impl.LastSubmitted())};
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
        impl.DiscardPending();
        return std::nullopt;
    }

    void Queue::Abandon()
    {
        m_Impl->owner.CheckThread();
        // An abandoned list has no published point. Earlier submissions keep their own
        // references, so discarding the unsubmitted commands is safe even on the error path.
        m_Impl->DiscardPending();
    }

    std::optional<RhiError> Queue::CheckPoint(SyncPoint point)
    {
        m_Impl->owner.CheckThread();
        if (m_Impl->owner.fault)
        {
            return *m_Impl->owner.fault;
        }
        if (point.m_QueueId != m_Impl->GetId() || !point.GetValue() ||
            point.GetValue() > m_Impl->LastSubmitted())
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
        if (point.GetValue() > m_Impl->LastCompleted())
        {
            if (auto error = m_Impl->Poll())
            {
                return std::move(*error);
            }
        }
        return point.GetValue() <= m_Impl->LastCompleted() ? CompletionStatus::Completed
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
