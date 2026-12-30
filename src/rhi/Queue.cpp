#include "RhiImpl.h"
#include "BindingArguments.h"

#include <algorithm>
#include <format>
#include <utility>

namespace origo::rhi
{
    void Queue::Impl::BatchResourceUses::Use(detail::ResourceUse& resource)
    {
        if (!resource.pending)
        {
            m_Uses.push_back(&resource);
            resource.pending = true;
        }
    }

    void Queue::Impl::BatchResourceUses::ReserveUses(size_t additional)
    {
        if (m_Uses.capacity() - m_Uses.size() < additional)
        {
            m_Uses.reserve(m_Uses.size() * 2 + additional);
        }
    }

    void Queue::Impl::BatchResourceUses::UseBindings(const detail::BindingBatch& batch)
    {
        // Multiple views can name the same resource. Reserve before mutating either list.
        const auto additionalUses = std::ranges::count_if(batch.uses, [](const auto* resource)
                                                          { return !resource->pending; });
        const auto additionalLayouts =
            std::ranges::count_if(batch.sampledTextures, [](const auto& use)
                                  { return !use.texture->PendingLayout(use.subresource); });
        ReserveUses(static_cast<size_t>(additionalUses));
        ReserveImageLayouts(static_cast<size_t>(additionalLayouts));
        for (auto* resource : batch.uses)
        {
            Use(*resource);
        }
        for (const auto& use : batch.sampledTextures)
        {
            SetImageLayout(*use.texture, ImageLayout::ShaderReadOnly, use.subresource);
        }
    }

    void Queue::Impl::BatchResourceUses::UseCopy(detail::ResourceUse& source,
                                                 detail::ResourceUse& destination,
                                                 detail::BufferSlot* readback)
    {
        // Allocate before registering either reference or replacing a readback record.
        const size_t additionalUses = static_cast<size_t>(!source.pending) + !destination.pending;
        ReserveUses(additionalUses);
        if (readback && std::ranges::find(m_Readbacks, readback) == m_Readbacks.end())
        {
            m_Readbacks.push_back(readback);
        }
        Use(source);
        Use(destination);
    }

    void Queue::Impl::BatchResourceUses::ReserveImageLayouts(size_t additional)
    {
        if (m_TransitionedTextures.capacity() - m_TransitionedTextures.size() < additional)
        {
            m_TransitionedTextures.reserve(m_TransitionedTextures.size() * 2 + additional);
        }
    }

    void Queue::Impl::BatchResourceUses::SetImageLayout(detail::TextureSlot& texture,
                                                        ImageLayout layout,
                                                        TextureSubresource subresource)
    {
        auto& pending = texture.PendingLayout(subresource);
        if (!pending)
        {
            m_TransitionedTextures.push_back({&texture, subresource});
        }
        pending = layout;
    }

    void Queue::Impl::BatchResourceUses::MarkHostReadBarrier(detail::BufferSlot& buffer)
    {
        if (std::ranges::find(m_Readbacks, &buffer) != m_Readbacks.end())
        {
            buffer.latestCopy->hostReadBarrier = true;
        }
    }

    void Queue::Impl::BatchResourceUses::Commit(uint64_t submittedValue)
    {
        for (auto* resource : m_Uses)
        {
            resource->lastSubmittedUse = submittedValue;
        }
        for (auto* buffer : m_Readbacks)
        {
            buffer->latestCopy->completion = submittedValue;
        }
        ClearPending();
    }

    void Queue::Impl::BatchResourceUses::Discard()
    {
        for (auto* buffer : m_Readbacks)
        {
            buffer->latestCopy.reset();
        }
        ClearPending();
    }

    void Queue::Impl::BatchResourceUses::ClearPending()
    {
        m_Readbacks.clear();
        for (const auto& use : m_TransitionedTextures)
        {
            use.texture->PendingLayout(use.subresource).reset();
        }
        m_TransitionedTextures.clear();
        for (auto* resource : m_Uses)
        {
            resource->pending = false;
        }
        m_Uses.clear();
    }

    Queue::Impl::~Impl() = default;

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
        owner.resources.completed = m_Completed;
        CollectTimestampPages();
        if (!owner.drained || !owner.descriptors)
        {
            owner.resources.Collect();
        }
    }

    void Queue::Impl::ReleaseStorageForShutdown()
    {
        ORIGO_DEV_ASSERT(!m_Batch);
        m_Storages.clear();
    }

    void Queue::Impl::ReleaseCompletedStorage()
    {
        const size_t recording = m_Batch ? m_Batch->storage : m_Storages.size();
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
        auto failureKind = RhiErrorKind::Backend;
        try
        {
            auto result = m_Backend.Wait(value, timeoutNs, context, failureKind);
            if (auto* error = std::get_if<RhiError>(&result))
            {
                failureKind = error->kind;
                return owner.RememberFault(std::move(*error));
            }
            if (std::get<CompletionStatus>(result) == CompletionStatus::Completed)
            {
                CompleteThrough(value);
            }
            return result;
        }
        catch (...)
        {
            owner.LatchFaultKind(failureKind);
            throw;
        }
    }

    RhiError Queue::Impl::DescribeTimeout(const char* context) const
    {
        return m_Backend.DescribeTimeout(context);
    }

    bool Queue::Impl::HasPendingImage() const
    {
        return m_Batch && m_Batch->swapchainTarget;
    }

    bool Queue::Impl::TargetsPendingImage(const detail::ResourceUse& image) const
    {
        return m_Batch && m_Batch->swapchainTarget == &image;
    }

    bool Queue::Impl::CanSubmitPending() const
    {
        if (!m_Batch)
        {
            return false;
        }
        const auto& batch = *m_Batch;
        return !batch.colorAttachment && batch.recording != Recording::Invalid &&
               (!batch.timestamps || batch.timestamps->state == detail::TimestampState::Sealed);
    }

    std::optional<RhiError> Queue::Impl::CheckRecording(const char* operation,
                                                        bool insideRendering) const
    {
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        if (!m_Batch || m_Batch->recording != Recording::Open ||
            (m_Batch->colorAttachment != nullptr) != insideRendering)
        {
            return detail::UsageError(operation, "command list is in the wrong recording state");
        }
        return {};
    }

    void Queue::Impl::UseResource(detail::ResourceUse& resource)
    {
        m_Batch->resourceUses.Use(resource);
    }

    void Queue::Impl::RecordBindings(const detail::BindingBatch& batch, detail::BindPoint point)
    {
        m_Batch->resourceUses.UseBindings(batch);
        auto prepared = batch.prepared;
        prepared.descriptors = batch.native;
        owner.descriptors->RecordBindings(Commands(), prepared, point);
    }

    const detail::TextureSlot& Queue::Impl::GetColorAttachment() const
    {
        return *m_Batch->colorAttachment;
    }

    AttachmentLoadOp Queue::Impl::GetColorLoad() const
    {
        return m_Batch->colorLoad;
    }

    const detail::TextureSlot* Queue::Impl::GetDepthAttachment() const
    {
        return m_Batch->depthAttachment;
    }

    void Queue::Impl::RecordDraw(detail::GraphicsPipelineSlot& pipeline,
                                 const detail::BindingBatch& batch, const DrawArguments& arguments)
    {
        RecordBindings(batch, detail::BindPoint::Graphics);
        auto& commands = Commands();
        pipeline.backend->Bind(commands);
        commands.Draw(arguments);
    }

    void Queue::Impl::RecordDrawMeshIndirect(detail::GraphicsPipelineSlot& pipeline,
                                             detail::BufferSlot& buffer,
                                             const detail::BindingBatch& batch,
                                             const DrawMeshIndirectArguments& arguments)
    {
        RecordBindings(batch, detail::BindPoint::Graphics);
        auto& commands = Commands();
        pipeline.backend->Bind(commands);
        commands.DrawMeshIndirect(*pipeline.backend, *buffer.backend, arguments);
    }

    void Queue::Impl::RecordDispatch(detail::PipelineSlot& pipeline,
                                     const detail::BindingBatch& batch,
                                     std::array<uint32_t, 3> groupCount)
    {
        RecordBindings(batch, detail::BindPoint::Compute);
        auto& commands = Commands();
        pipeline.backend->Bind(commands);
        commands.Dispatch(groupCount);
    }

    std::optional<RhiError> Queue::Impl::UseSwapchainImage(detail::TextureSlot& image,
                                                           const char* operation)
    {
        auto& batch = *m_Batch;
        if (batch.swapchainTarget && batch.swapchainTarget != &image)
        {
            return detail::UsageError(operation,
                                      "the batch already writes another swapchain image");
        }
        batch.resourceUses.Use(image);
        batch.swapchainTarget = &image;
        return {};
    }

    detail::CommandStorage& Queue::Impl::Commands() const
    {
        return *m_Storages[m_Batch->storage].backend;
    }

    TextureSubresource Queue::Impl::GetColorSubresource() const
    {
        return m_Batch->colorSubresource;
    }

    TextureSubresource Queue::Impl::GetDepthSubresource() const
    {
        return m_Batch->depthSubresource;
    }

    void Queue::Impl::RecordTextureBarrier(detail::TextureSlot& texture,
                                           const TextureTransition& transition,
                                           TextureSubresourceRange range)
    {
        // An acquired image still needs an initial transition before it can be rendered.
        if (!texture.swapchainImage || transition.before != transition.after)
        {
            auto& uses = m_Batch->resourceUses;
            size_t missing = 0;
            detail::ForEachSubresource(range, [&](TextureSubresource subresource)
                                       { missing += !texture.PendingLayout(subresource); });
            uses.ReserveImageLayouts(missing);
            detail::ForEachSubresource(
                range, [&](TextureSubresource subresource)
                { uses.SetImageLayout(texture, transition.after, subresource); });
        }
        Commands().Barrier(*texture.backend, transition, range);
    }

    void Queue::Impl::RecordBufferBarrier(detail::BufferSlot& buffer, AccessScope source,
                                          AccessScope destination)
    {
        auto& uses = m_Batch->resourceUses;
        uses.Use(buffer);
        Commands().Barrier(*buffer.backend, source, destination);
        if (source.access == Access::CopyWrite && destination.access == Access::HostRead)
        {
            uses.MarkHostReadBarrier(buffer);
        }
    }

    std::optional<RhiError>
    Queue::Impl::RecordBeginRendering(detail::TextureSlot& texture, TextureSubresource target,
                                      const ColorAttachmentOps& color, detail::TextureSlot* depth,
                                      const std::optional<DepthAttachment>& depthAttachment,
                                      const char* operation)
    {
        const auto depthSubresource =
            depth ? depthAttachment->target.subresource : TextureSubresource{};
        auto& uses = m_Batch->resourceUses;
        uses.ReserveImageLayouts(size_t{!texture.PendingLayout(target)} +
                                 (depth && !depth->PendingLayout(depthSubresource)));
        uses.ReserveUses(size_t{!texture.pending} + (depth && !depth->pending));
        if (texture.swapchainImage)
        {
            if (auto error = UseSwapchainImage(texture, operation))
            {
                return error;
            }
        }
        else
        {
            uses.Use(texture);
        }
        uses.SetImageLayout(texture, ImageLayout::ColorAttachment, target);
        if (depth)
        {
            uses.Use(*depth);
            uses.SetImageLayout(*depth, ImageLayout::DepthAttachment, depthSubresource);
        }
        const auto nativeDepth =
            depth ? std::optional{detail::DepthTarget{*depth->backend, depthSubresource,
                                                      depthAttachment->load, depthAttachment->store,
                                                      depthAttachment->clearDepth}}
                  : std::nullopt;
        Commands().BeginRendering(*texture.backend, texture.desc, color, target, nativeDepth);
        m_Batch->colorAttachment = &texture;
        m_Batch->colorSubresource = target;
        m_Batch->colorLoad = color.load;
        m_Batch->depthAttachment = depth;
        m_Batch->depthSubresource = depthSubresource;
        return {};
    }

    void Queue::Impl::RecordEndRendering()
    {
        Commands().EndRendering();
        m_Batch->colorAttachment = nullptr;
        m_Batch->depthAttachment = nullptr;
    }

    uint64_t Queue::Impl::RecordBufferCopy(detail::BufferSlot& source,
                                           detail::BufferSlot& destination, BufferCopyRegion region)
    {
        const bool readback = destination.desc.memoryUsage == MemoryUsage::Readback;
        m_Batch->resourceUses.UseCopy(source, destination, readback ? &destination : nullptr);
        Commands().Copy(*source.backend, *destination.backend, region);
        if (readback)
        {
            return destination.SetReadback(region.destinationOffsetBytes,
                                           static_cast<size_t>(region.sizeBytes));
        }
        return 0;
    }

    void Queue::Impl::RecordTextureUpload(detail::BufferSlot& source,
                                          detail::TextureSlot& destination,
                                          BufferImageLayout layout, TextureSubresource subresource)
    {
        auto& uses = m_Batch->resourceUses;
        uses.ReserveImageLayouts(!destination.PendingLayout(subresource));
        uses.UseCopy(source, destination);
        uses.SetImageLayout(destination, ImageLayout::CopyDestination, subresource);
        Commands().Copy(*source.backend, *destination.backend, destination.desc, layout,
                        subresource);
    }

    uint64_t Queue::Impl::RecordReadbackCopy(detail::TextureSlot& source,
                                             detail::BufferSlot& destination,
                                             BufferImageLayout layout, size_t sizeBytes,
                                             TextureSubresource subresource)
    {
        TextureReadbackInfo textureCopy{source.desc, layout, subresource,
                                        GetMipExtent(source.desc, subresource.mip)};
        auto& uses = m_Batch->resourceUses;
        uses.ReserveImageLayouts(!source.PendingLayout(subresource));
        uses.UseCopy(source, destination, &destination);
        uses.SetImageLayout(source, ImageLayout::CopySource, subresource);
        Commands().Copy(*source.backend, source.desc, *destination.backend, layout, subresource);
        return destination.SetReadback(layout.offsetBytes, sizeBytes, std::move(textureCopy));
    }

    std::optional<RhiError>
    Queue::Impl::RecordImageReturn(detail::TextureSlot& image,
                                   detail::RecordReturnCommands recordReturn)
    {
        if (auto error = RestartPendingRecording())
        {
            return error;
        }
        auto& batch = *m_Batch;
        batch.resourceUses.Use(image);
        batch.swapchainTarget = &image;
        batch.resourceUses.SetImageLayout(image, ImageLayout::Present);
        recordReturn(Commands(), *image.backend, image.desc);
        return {};
    }

    std::optional<RhiError> Queue::Impl::RestartPendingRecording()
    {
        auto& batch = *m_Batch;
        auto& storage = m_Storages[batch.storage].backend;
        if (!storage)
        {
            // A failed reset discarded the native storage, not the pending batch or acquisition.
            auto created = m_Backend.CreateStorage();
            if (auto* error = std::get_if<RhiError>(&created))
            {
                return owner.RememberFault(std::move(*error));
            }
            storage = std::get<std::unique_ptr<detail::CommandStorage>>(std::move(created));
        }
        else if (auto error = storage->Reset())
        {
            auto failure = owner.RememberFault(std::move(*error));
            storage.reset();
            batch.recording = Recording::Invalid;
            return failure;
        }
        // Replace the recorded work without releasing the batch's reserved timeline value.
        DiscardTimestamps();
        batch.resourceUses.Discard();
        owner.resources.Collect();
        batch.swapchainTarget = nullptr;
        batch.colorAttachment = nullptr;
        batch.depthAttachment = nullptr;
        batch.recording = Recording::Invalid;
        if (auto error = storage->Begin())
        {
            return owner.RememberFault(std::move(*error));
        }
        batch.recording = Recording::Open;
        return {};
    }

    Queue::Impl::SubmitOutcome Queue::Impl::SubmitPending(const detail::SubmissionSync* present,
                                                          const char* context, RhiError& error)
    {
        auto& batch = *m_Batch;
        auto& commands = Commands();
        if (batch.recording == Recording::Open)
        {
            if (auto* page = batch.timestamps)
            {
                // Resolve once at the tail, never again when resubmitting an executable list.
                batch.recording = Recording::Invalid;
                if (auto failed = page->backend->Resolve(commands, page->written))
                {
                    error = owner.RememberFault(std::move(*failed));
                    return SubmitOutcome::Unfinished;
                }
            }
            if (auto failed = commands.End())
            {
                batch.recording = Recording::Invalid;
                error = owner.RememberFault(std::move(*failed));
                return SubmitOutcome::Unfinished;
            }
            batch.recording = Recording::Executable;
        }
        detail::NativeSubmission result;
        try
        {
            m_Backend.Submit(commands, batch.reservedValue, present, context, result);
        }
        catch (...)
        {
            // The disposition is allocation independent, including a successful signal.
            result.error.operation.clear();
            result.error.message.clear();
            result.error.backendCode.reset();
        }
        if (result.state == detail::SubmitState::NotEnqueued)
        {
            error = std::move(result.error);
            return SubmitOutcome::NotEnqueued;
        }
        if (result.state != detail::SubmitState::Enqueued)
        {
            result.error.kind = result.state == detail::SubmitState::DeviceLost
                                    ? RhiErrorKind::DeviceLost
                                    : RhiErrorKind::ExecutionUnknown;
            owner.LatchFault(result.error);
            error = std::move(result.error);
            // Unknown work cannot be reset. Backend retention protects its storage and payloads.
            m_Storages[batch.storage].backend.reset();
            if (batch.timestamps)
            {
                batch.timestamps->state = detail::TimestampState::Failed;
            }
            batch.resourceUses.Discard();
            ReleaseSettledBatch();
            return SubmitOutcome::Lost;
        }
        CommitSubmittedBatch();
        return SubmitOutcome::Enqueued;
    }

    void Queue::Impl::CommitSubmittedBatch()
    {
        auto& batch = *m_Batch;
        m_Storages[batch.storage].lastSubmission = batch.reservedValue;
        m_Submitted = batch.reservedValue;
        if (auto* page = batch.timestamps)
        {
            page->submitted = batch.reservedValue;
            page->state = detail::TimestampState::Submitted;
        }
        batch.resourceUses.Commit(batch.reservedValue);
        ReleaseSettledBatch();
    }

    void Queue::Impl::DiscardPending()
    {
        auto& batch = *m_Batch;
        auto& storage = m_Storages[batch.storage].backend;
        if (owner.fault || batch.recording == Recording::Invalid)
        {
            storage.reset();
        }
        else if (auto error = storage->Reset())
        {
            static_cast<void>(owner.RememberFault(std::move(*error)));
            storage.reset();
        }
        DiscardTimestamps();
        batch.resourceUses.Discard();
        ReleaseSettledBatch();
    }

    void Queue::Impl::ReleaseSettledBatch()
    {
        m_Batch.reset();
        owner.resources.Collect();
    }

    void Queue::Impl::AppendCompletion(RhiError& error) const
    {
        error.message += std::format("; last submitted timeline {}, last confirmed timeline {}",
                                     m_Submitted, m_Completed);
    }

    std::optional<RhiError> Queue::Impl::BeginBatch()
    {
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        if (m_Batch)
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
        m_Batch.emplace(Batch{m_Submitted + 1, index});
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
        if (target.pendingLayout != ImageLayout::Present)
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
        if (impl.owner.fault)
        {
            return *impl.owner.fault;
        }
        return std::nullopt;
    }

    void Queue::Abandon()
    {
        m_Impl->owner.CheckThread();
        // An abandoned list has no published point. Earlier submissions keep their own
        // completion requirements, so discarding the unsubmitted commands is safe even on the error path.
        m_Impl->DiscardPending();
    }

    bool Queue::Owns(SyncPoint point) const
    {
        m_Impl->owner.CheckThread();
        return point.m_QueueId == m_Impl->GetId();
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
