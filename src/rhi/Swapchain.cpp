#include "RhiImpl.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <format>

namespace origo::rhi
{
    namespace
    {
        std::atomic<uint64_t> nextAcquisitionId{1};
    }

    Swapchain::Impl::Impl(Device::Impl& device, Queue& present, Surface::Impl& target,
                          std::unique_ptr<detail::SwapchainBackend> backend)
        : owner(device), presentQueue(present), queue(*present.m_Impl), surface(target),
          backend(std::move(backend))
    {
        this->backend->SetImageLifetime(*this);
        ++owner.liveChildren;
    }

    Swapchain::Impl::~Impl()
    {
        owner.CheckThread();
        // A remaining token would point at a destroyed implementation.
        ORIGO_DEV_ASSERT(!outstanding || !outstanding->held);
        if (needsDrain)
        {
            try
            {
                if (const auto error = Drain())
                {
                    std::fprintf(stderr, "swapchain teardown: completion unconfirmed (%s: %s)\n",
                                 error->operation.c_str(), error->message.c_str());
                }
            }
            catch (...)
            {
                std::fputs("swapchain teardown: completion unconfirmed (drain threw)\n", stderr);
            }
        }
        if (retain)
        {
            owner.RetainNativeUntilExit();
        }
        // Drain (or native retention) has settled all generations. Remove their registry
        // entries before the backend releases the images and attachment views it owns.
        while (!generations.empty())
        {
            ReleaseImages(generations.back().number);
        }
        backend.reset();
        --owner.liveChildren;
    }

    bool Swapchain::Impl::Holds(uint64_t acquisitionId, Stage stage) const
    {
        return outstanding && outstanding->held && outstanding->acquisitionId == acquisitionId &&
               outstanding->stage == stage;
    }

    std::optional<RhiError> Swapchain::Impl::CheckToken(const Impl* tokenOwner,
                                                        uint64_t acquisitionId, Stage stage,
                                                        const char* operation) const
    {
        owner.CheckThread();
        if (tokenOwner != this || !Holds(acquisitionId, stage))
        {
            return detail::UsageError(operation,
                                      stage == Stage::Acquired
                                          ? "the image is not this swapchain's acquired image"
                                          : "the image is not this swapchain's presentable image");
        }
        return {};
    }

    TextureHandle Swapchain::Impl::CurrentImage(uint32_t index) const
    {
        return generations.back().images[index];
    }

    detail::TextureSlot& Swapchain::Impl::Target() const
    {
        return owner.resources.textures.BorrowedSlot(CurrentImage(outstanding->imageIndex));
    }

    std::optional<RhiError> Swapchain::Impl::RefreshImages()
    {
        const auto info = backend->GetInfo();
        auto& generation = generations.emplace_back(Generation{info.generation, {}});
        generation.images.reserve(info.imageCount);
        auto& registry = owner.resources.textures;
        for (uint32_t imageIndex = 0; imageIndex < info.imageCount; ++imageIndex)
        {
            auto native = backend->BorrowImage(imageIndex);
            const auto index = registry.Reserve();
            if (!index)
            {
                ReleaseImages(generation.number);
                return RhiError{"register swapchain images", "texture slots are exhausted"};
            }
            detail::TextureSlot slot;
            slot.desc = {info.extent.width, info.extent.height, info.format,
                         TextureUsage::ColorAttachment};
            slot.backend = std::move(native);
            slot.swapchainImage = true;
            slot.presentationPending = true;
            generation.images.push_back(registry.Publish(index, std::move(slot)));
        }
        return {};
    }

    void Swapchain::Impl::RetireImages(uint64_t generation)
    {
        const auto found = std::ranges::find(generations, generation, &Generation::number);
        if (found != generations.end())
        {
            for (const auto image : found->images)
            {
                owner.resources.textures.Retire(image);
            }
        }
    }

    void Swapchain::Impl::ReleaseImages(uint64_t generation)
    {
        const auto found = std::ranges::find(generations, generation, &Generation::number);
        if (found == generations.end())
        {
            return;
        }
        auto& registry = owner.resources.textures;
        for (const auto image : found->images)
        {
            registry.Retire(image);
            registry.BorrowedSlot(image).presentationPending = false;
        }
        generations.erase(found);
        owner.resources.Collect();
    }

    std::variant<const detail::SubmissionSync*, RhiError> Swapchain::Impl::PrepareSubmission()
    {
        auto result = backend->PrepareSubmit(outstanding->imageIndex);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return owner.RememberFault(std::move(*error));
        }
        return result;
    }

    PresentableImage Swapchain::Impl::Submitted(uint64_t value)
    {
        auto& image = *outstanding;
        backend->Submitted(image.imageIndex, value);
        image.stage = Stage::Presentable;
        image.point = value;
        return PresentableImage(*this, image.acquisitionId, image.generation, image.imageIndex);
    }

    void Swapchain::Impl::Lose()
    {
        outstanding->held = false;
    }

    bool Swapchain::Impl::HasPendingImageUse() const
    {
        return outstanding && queue.TargetsPendingImage(Target());
    }

    std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
    Swapchain::Impl::Release(AcquiredImage& image, CommandList* list)
    {
        if (list)
        {
            auto cancelled = presentQueue.Cancel(std::move(*list));
            if (auto* error = std::get_if<RhiError>(&cancelled))
            {
                return std::move(*error);
            }
            if (auto* retry = std::get_if<NotEnqueued>(&cancelled))
            {
                return CancelNotEnqueued{std::move(retry->error), std::move(image),
                                         std::move(retry->list)};
            }
        }
        else if (HasPendingImageUse())
        {
            return detail::UsageError("cancel acquired image",
                                      "the pending list uses the acquired image");
        }
        outstanding.reset();
        image.m_Owner = nullptr;
        return ReleasedImage{};
    }

    std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
    Swapchain::Impl::Return(AcquiredImage& image, CommandList& list,
                            detail::RecordReturnCommands recordReturn)
    {
        if (!presentQueue.IsPending(list))
        {
            return detail::UsageError("cancel acquired image",
                                      "the list is not the present queue's pending batch");
        }
        if (auto error = queue.RecordImageReturn(Target(), recordReturn))
        {
            return std::move(*error);
        }
        auto sync = PrepareSubmission();
        if (auto* error = std::get_if<RhiError>(&sync))
        {
            return std::move(*error);
        }
        RhiError error;
        switch (queue.SubmitPending(std::get<const detail::SubmissionSync*>(sync),
                                    "swapchain image return", error))
        {
        case Queue::Impl::SubmitOutcome::Enqueued:
            Queue::Detach(list);
            image.m_Owner = nullptr;
            return ReturnedImage{SyncPoint(queue.GetId(), queue.LastSubmitted()),
                                 Submitted(queue.LastSubmitted())};
        case Queue::Impl::SubmitOutcome::NotEnqueued:
            return CancelNotEnqueued{std::move(error), std::move(image), std::move(list)};
        case Queue::Impl::SubmitOutcome::Lost:
            Queue::Detach(list);
            image.m_Owner = nullptr;
            Lose();
            break;
        case Queue::Impl::SubmitOutcome::Unfinished:
            break;
        }
        return error;
    }

    std::optional<RhiError> Swapchain::Impl::Drain()
    try
    {
        // Shutdown has already taken ownership. An exception must neither retry the
        // interrupted wait nor let the destructor release unconfirmed native objects.
        needsDrain = false;
        retain = true;
        if (HasPendingImageUse())
        {
            return detail::UsageError("swapchain shutdown", "a pending list uses its image");
        }
        if (owner.fault && owner.fault->kind == RhiErrorKind::ExecutionUnknown)
        {
            return *owner.fault;
        }
        // After a confirmed device loss the GPU no longer uses the objects.
        const auto stop = [this](RhiError error)
        {
            retain = error.kind != RhiErrorKind::DeviceLost;
            // Preserve the normal fallback for a reported error, including device loss.
            // An indeterminate execution must never re-enter the wait path.
            needsDrain = error.kind != RhiErrorKind::ExecutionUnknown;
            return error;
        };
        if (const auto submitted = queue.LastSubmitted())
        {
            auto waited =
                queue.WaitNative(submitted, detail::kGraphicsWaitTimeoutNs, "swapchain shutdown");
            if (auto* error = std::get_if<RhiError>(&waited))
            {
                return stop(std::move(*error));
            }
            if (std::get<CompletionStatus>(waited) == CompletionStatus::Timeout)
            {
                return stop(queue.DescribeTimeout("swapchain shutdown: graphics timeline"));
            }
        }
        if (auto error = backend->DrainPresentation(queue))
        {
            return stop(owner.RememberFault(std::move(*error)));
        }
        retain = false;
        return {};
    }
    catch (...)
    {
        owner.LatchFaultKind(RhiErrorKind::ExecutionUnknown);
        retain = owner.fault->kind != RhiErrorKind::DeviceLost;
        throw;
    }

    RhiError Swapchain::Impl::DescribeShutdown(RhiError error) const
    {
        detail::AppendShutdownContext(
            error,
            [&]
            {
                queue.AppendCompletion(error);
                if (!outstanding)
                {
                    error.message += "; no unreturned image";
                    return;
                }
                const auto& image = *outstanding;
                error.message +=
                    std::format("; unreturned acquisition {} (generation {}, image {}, ",
                                image.acquisitionId, image.generation, image.imageIndex);
                error.message += image.stage == Stage::Acquired
                                     ? std::string("acquired)")
                                     : std::format("submitted at timeline {})", image.point);
            });
        return error;
    }

    AcquiredImage::~AcquiredImage()
    {
        if (m_Owner)
        {
            m_Owner->owner.CheckThread();
            m_Owner->Lose();
        }
    }

    PresentableImage::~PresentableImage()
    {
        if (m_Owner)
        {
            m_Owner->owner.CheckThread();
            m_Owner->Lose();
        }
    }

    Swapchain::Swapchain(std::unique_ptr<Impl> impl) : m_Impl(std::move(impl))
    {
    }
    Swapchain::Swapchain(Swapchain&&) noexcept = default;
    Swapchain::~Swapchain() = default;

    std::variant<Swapchain, RhiError> Swapchain::Create(Device& device, Queue& presentQueue,
                                                        Surface& surface, const SwapchainDesc& desc)
    {
        constexpr const char* operation = "create swapchain";
        auto& owner = *device.m_Impl;
        owner.CheckThread();
        if (owner.fault)
        {
            return *owner.fault;
        }
        if (!owner.presentation)
        {
            return detail::UsageError(operation, "the device was created without presentation");
        }
        if (&presentQueue != &owner.graphics)
        {
            return detail::UsageError(operation,
                                      "the present queue is not the device's graphics queue");
        }
        auto& target = *surface.m_Impl;
        if (&*target.instance != &*owner.instance)
        {
            return detail::UsageError(operation, "the surface comes from another instance");
        }
        switch (desc.presentMode)
        {
        case PresentMode::Fifo:
        case PresentMode::Mailbox:
        case PresentMode::Immediate:
            break;
        default:
            return detail::UsageError(operation, "unknown present mode");
        }
        auto created = owner.backend->CreateSwapchain(*target.backend, desc);
        if (auto* error = std::get_if<RhiError>(&created))
        {
            return owner.RememberFault(std::move(*error));
        }
        auto impl = std::make_unique<Impl>(
            owner, presentQueue, target,
            std::get<std::unique_ptr<detail::SwapchainBackend>>(std::move(created)));
        if (auto error = impl->RefreshImages())
        {
            return std::move(*error);
        }
        return Swapchain(std::move(impl));
    }

    std::optional<RhiError> Swapchain::Shutdown() &&
    {
        constexpr const char* operation = "swapchain shutdown";
        if (!m_Impl)
        {
            return detail::UsageError(operation, "no swapchain");
        }
        m_Impl->owner.CheckThread();
        if (m_Impl->outstanding && m_Impl->outstanding->held)
        {
            return detail::UsageError(operation, "present or return the outstanding image first");
        }
        if (m_Impl->HasPendingImageUse())
        {
            return detail::UsageError(operation, "a pending list uses a swapchain image");
        }
        auto impl = std::move(m_Impl);
        if (auto error = impl->Drain())
        {
            try
            {
                return impl->DescribeShutdown(std::move(*error));
            }
            catch (...)
            {
                // Even transferring the report can fail. The caller must see a terminal
                // fault before losing the only wrapper that can check presentation.
                impl->owner.LatchFaultKind(RhiErrorKind::ExecutionUnknown);
                throw;
            }
        }
        if (impl->owner.fault)
        {
            return impl->DescribeShutdown(*impl->owner.fault);
        }
        if (impl->outstanding)
        {
            return impl->DescribeShutdown(
                detail::UsageError(operation, "an acquired image was never returned"));
        }
        return {};
    }

    SwapchainInfo Swapchain::GetInfo() const
    {
        m_Impl->owner.CheckThread();
        return m_Impl->backend->GetInfo();
    }

    std::variant<AcquiredImage, AcquireStatus, RhiError> Swapchain::Acquire(uint64_t timeoutNs)
    {
        auto& impl = *m_Impl;
        impl.owner.CheckThread();
        if (impl.owner.fault)
        {
            return *impl.owner.fault;
        }
        if (impl.registrationError)
        {
            return *impl.registrationError;
        }
        if (impl.outstanding)
        {
            return detail::UsageError("acquire swapchain image",
                                      "present or return the outstanding image first");
        }
        auto acquired = impl.backend->Acquire(timeoutNs, impl.queue);
        if (auto* error = std::get_if<RhiError>(&acquired))
        {
            return impl.owner.RememberFault(std::move(*error));
        }
        if (const auto* status = std::get_if<AcquireStatus>(&acquired))
        {
            return *status;
        }
        const auto [index, suboptimal] = std::get<detail::AcquiredIndex>(acquired);
        const auto generation = impl.backend->GetInfo().generation;
        const auto id = nextAcquisitionId.fetch_add(1, std::memory_order_relaxed);
        impl.outstanding = Impl::Outstanding{id, generation, index};
        return AcquiredImage(impl, impl.CurrentImage(index), id, generation, index, suboptimal);
    }

    std::variant<PresentStatus, PresentNotEnqueued, RhiError>
    Swapchain::Present(PresentableImage&& image)
    {
        auto& impl = *m_Impl;
        if (auto error = impl.CheckToken(image.m_Owner, image.m_AcquisitionId,
                                         Impl::Stage::Presentable, "present"))
        {
            return std::move(*error);
        }
        if (impl.owner.fault)
        {
            return *impl.owner.fault;
        }
        using Result = std::variant<PresentStatus, PresentNotEnqueued, RhiError>;
        auto disposition = detail::SubmitState::ExecutionUnknown;
        auto result = [&]
        {
            try
            {
                return impl.backend->Present(impl.outstanding->imageIndex, impl.queue, disposition);
            }
            catch (...)
            {
                // A failed report cannot change the queue effect. A rejected image stays
                // with the caller even if constructing the retry result also throws.
                if (disposition == detail::SubmitState::NotEnqueued)
                {
                    return detail::NativePresentResult{
                        std::in_place_type<detail::NativeNotEnqueued>};
                }
                image.m_Owner = nullptr;
                if (disposition == detail::SubmitState::Enqueued)
                {
                    impl.outstanding.reset();
                }
                else
                {
                    impl.Lose();
                    impl.owner.LatchFaultKind(disposition == detail::SubmitState::DeviceLost
                                                  ? RhiErrorKind::DeviceLost
                                                  : RhiErrorKind::ExecutionUnknown);
                }
                throw;
            }
        }();
        if (auto* error = std::get_if<RhiError>(&result))
        {
            impl.owner.LatchFault(*error);
            return std::move(*error);
        }
        if (auto* retry = std::get_if<detail::NativeNotEnqueued>(&result))
        {
            return Result{std::in_place_type<PresentNotEnqueued>, std::move(retry->error),
                          std::move(image)};
        }
        image.m_Owner = nullptr;
        if (auto* failed = std::get_if<detail::NativePresentError>(&result))
        {
            if (failed->returned)
            {
                impl.outstanding.reset();
            }
            else
            {
                impl.Lose();
            }
            impl.owner.LatchFault(failed->error);
            return std::move(failed->error);
        }
        impl.outstanding.reset();
        return std::get<PresentStatus>(result);
    }

    std::optional<RhiError> Swapchain::ValidateAcquiredImage(const Queue& queue,
                                                             const AcquiredImage& image) const
    {
        constexpr auto operation = "validate acquired image";
        const auto& impl = *m_Impl;
        if (auto error = impl.CheckToken(image.m_Owner, image.m_AcquisitionId,
                                         Impl::Stage::Acquired, operation))
        {
            return error;
        }
        if (&queue != &impl.presentQueue || image.GetGeneration() != impl.outstanding->generation ||
            image.GetImageIndex() != impl.outstanding->imageIndex)
        {
            return detail::UsageError(operation,
                                      "the queue or image generation differs from the acquire");
        }
        return {};
    }

    std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
    Swapchain::CancelAcquired(AcquiredImage&& image)
    {
        auto& impl = *m_Impl;
        if (auto error = impl.CheckToken(image.m_Owner, image.m_AcquisitionId,
                                         Impl::Stage::Acquired, "cancel acquired image"))
        {
            return std::move(*error);
        }
        if (impl.owner.fault)
        {
            return *impl.owner.fault;
        }
        const auto recordReturn = impl.backend->GetReturnRecorder();
        if (!recordReturn)
        {
            return impl.Release(image, nullptr);
        }
        auto begun = impl.presentQueue.Begin();
        if (auto* error = std::get_if<RhiError>(&begun))
        {
            return std::move(*error);
        }
        return impl.Return(image, std::get<CommandList>(begun), recordReturn);
    }

    std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
    Swapchain::CancelAcquired(AcquiredImage&& image, CommandList&& list)
    {
        auto& impl = *m_Impl;
        if (auto error = impl.CheckToken(image.m_Owner, image.m_AcquisitionId,
                                         Impl::Stage::Acquired, "cancel acquired image"))
        {
            return std::move(*error);
        }
        if (impl.owner.fault)
        {
            return *impl.owner.fault;
        }
        const auto recordReturn = impl.backend->GetReturnRecorder();
        if (!recordReturn)
        {
            return impl.Release(image, &list);
        }
        return impl.Return(image, list, recordReturn);
    }

    std::variant<RebuildStatus, RhiError> Swapchain::Rebuild(Extent2D extent)
    {
        constexpr const char* operation = "rebuild swapchain";
        auto& impl = *m_Impl;
        impl.owner.CheckThread();
        if (impl.owner.fault)
        {
            return *impl.owner.fault;
        }
        if (impl.outstanding)
        {
            return detail::UsageError(operation, "present or return the outstanding image first");
        }
        const auto generation = impl.backend->GetInfo().generation;
        auto result = impl.backend->Rebuild(extent, impl.queue);
        // A native generation can change even if collecting older generations fails.
        if (impl.backend->GetInfo().generation != generation)
        {
            impl.registrationError = impl.RefreshImages();
        }
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return impl.owner.RememberFault(std::move(*error));
        }
        if (impl.registrationError)
        {
            return *impl.registrationError;
        }
        return result;
    }
}
