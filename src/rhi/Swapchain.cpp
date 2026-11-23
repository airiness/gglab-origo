#include "RhiImpl.h"

#include <atomic>
#include <cstdio>
#include <format>

namespace origo::rhi
{
    namespace
    {
        constexpr std::array<float, 4> kReturnColor{0.0f, 0.0f, 0.0f, 1.0f};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr AccessScope kNoAccess{PipelineStage::None, Access::None};
        std::atomic<uint64_t> nextAcquisitionId{1};

    }

    Swapchain::Impl::Impl(Device::Impl& device, Queue& present, Surface::Impl& target,
                          std::unique_ptr<detail::SwapchainBackend> backend)
        : owner(device), presentQueue(present), queue(*present.m_Impl), surface(target),
          backend(std::move(backend))
    {
        RefreshImages();
        ++owner.liveChildren;
    }

    Swapchain::Impl::~Impl()
    {
        owner.CheckThread();
        // A remaining token would point at a destroyed implementation.
        ORIGO_DEV_ASSERT(!outstanding || !outstanding->held);
        if (!drained)
        {
            // A failed explicit shutdown, including a simulated one, is not permission to free
            // live objects. Only the real fallback result decides.
            owner.backend->DisableSimulation();
            if (const auto error = Drain())
            {
                // The window checks treat this marker as a failure: real results could not
                // confirm completion either.
                std::fprintf(stderr, "swapchain teardown: completion unconfirmed (%s: %s)\n",
                             error->operation.c_str(), error->message.c_str());
            }
        }
        if (retain)
        {
            owner.RetainNativeUntilExit();
        }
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

    detail::ResourceUse* Swapchain::Impl::Target()
    {
        return textures[outstanding->imageIndex].m_Impl.get();
    }

    void Swapchain::Impl::RefreshImages()
    {
        const auto info = backend->GetInfo();
        textures.clear();
        textures.reserve(info.imageCount);
        for (uint32_t index = 0; index < info.imageCount; ++index)
        {
            auto texture = std::make_shared<Texture::Impl>(
                owner, TextureDesc{info.extent.width, info.extent.height, info.format});
            texture->backend = backend->BorrowImage(index);
            texture->swapchainImage = true;
            textures.push_back(Texture(std::move(texture)));
        }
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
        textures[image.imageIndex].m_Impl->acquired = false;
        return PresentableImage(*this, image.acquisitionId, image.generation, image.imageIndex);
    }

    void Swapchain::Impl::Lose()
    {
        outstanding->held = false;
    }

    bool Swapchain::Impl::HasPendingImageUse() const
    {
        return outstanding && queue.pending &&
               queue.batches.back().swapchainTarget ==
                   textures[outstanding->imageIndex].m_Impl.get();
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
        textures[outstanding->imageIndex].m_Impl->acquired = false;
        outstanding.reset();
        image.m_Owner = nullptr;
        return ReleasedImage{};
    }

    std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
    Swapchain::Impl::Return(AcquiredImage& image, CommandList& list)
    {
        if (!presentQueue.IsPending(list))
        {
            return detail::UsageError("cancel acquired image",
                                      "the list is not the present queue's pending batch");
        }
        if (auto error = queue.RestartBatch())
        {
            return std::move(*error);
        }
        // The return clears the image and leaves it presentable.
        const auto& texture = image.GetTexture();
        if (auto error =
                list.Barrier(texture, {ImageLayout::Undefined, ImageLayout::ColorAttachment,
                                       kNoAccess, kColorWrite}))
        {
            return std::move(*error);
        }
        if (auto error = list.BeginRendering(texture, kReturnColor))
        {
            return std::move(*error);
        }
        if (auto error = list.EndRendering())
        {
            return std::move(*error);
        }
        if (auto error = list.Barrier(texture, {ImageLayout::ColorAttachment, ImageLayout::Present,
                                                kColorWrite, kNoAccess}))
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
            return ReturnedImage{SyncPoint(queue.id, queue.submitted), Submitted(queue.submitted)};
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
    {
        drained = true;
        retain = false;
        if (HasPendingImageUse())
        {
            retain = true;
            return detail::UsageError("swapchain shutdown", "a pending list uses its image");
        }
        if (owner.fault && owner.fault->kind == RhiErrorKind::ExecutionUnknown)
        {
            retain = true;
            return owner.fault;
        }
        // After a confirmed device loss the GPU no longer uses the objects.
        const auto stop = [this](RhiError error)
        {
            drained = false;
            retain = error.kind != RhiErrorKind::DeviceLost;
            return error;
        };
        if (queue.submitted)
        {
            auto waited = queue.WaitNative(queue.submitted, detail::kGraphicsWaitTimeoutNs,
                                           detail::WaitKind::Shutdown, "swapchain shutdown");
            if (auto* error = std::get_if<RhiError>(&waited))
            {
                return stop(std::move(*error));
            }
            if (std::get<CompletionStatus>(waited) == CompletionStatus::Timeout)
            {
                return stop(queue.backend.DescribeTimeout("swapchain shutdown: graphics timeline"));
            }
        }
        if (auto error = backend->DrainPresentation(queue))
        {
            return stop(owner.RememberFault(std::move(*error)));
        }
        return {};
    }

    RhiError Swapchain::Impl::DescribeShutdown(RhiError error) const
    {
        error = queue.DescribeCompletion(std::move(error));
        if (!outstanding)
        {
            error.message += "; no unreturned image";
            return error;
        }
        const auto& image = *outstanding;
        error.message += std::format("; unreturned acquisition {} (generation {}, image {}, ",
                                     image.acquisitionId, image.generation, image.imageIndex);
        error.message += image.stage == Stage::Acquired
                             ? std::string("acquired)")
                             : std::format("submitted at timeline {})", image.point);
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
        auto created = owner.backend->CreateSwapchain(*target.backend, desc);
        if (auto* error = std::get_if<RhiError>(&created))
        {
            return owner.RememberFault(std::move(*error));
        }
        return Swapchain(std::make_unique<Impl>(
            owner, presentQueue, target,
            std::get<std::unique_ptr<detail::SwapchainBackend>>(std::move(created))));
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
            return impl->DescribeShutdown(std::move(*error));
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
        auto& texture = impl.textures[index];
        texture.m_Impl->acquired = true;
        const auto generation = impl.backend->GetInfo().generation;
        const auto id = nextAcquisitionId.fetch_add(1, std::memory_order_relaxed);
        impl.outstanding = Impl::Outstanding{id, generation, index};
        return AcquiredImage(impl, texture, id, generation, index, suboptimal);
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
        const auto& outstanding = *impl.outstanding;
        auto result = impl.backend->Present(outstanding.imageIndex, outstanding.point, impl.queue);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return impl.owner.RememberFault(std::move(*error));
        }
        if (auto* retry = std::get_if<detail::NativeNotEnqueued>(&result))
        {
            return PresentNotEnqueued{std::move(retry->error), std::move(image)};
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
            return impl.owner.RememberFault(std::move(failed->error));
        }
        impl.outstanding.reset();
        return std::get<PresentStatus>(result);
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
        if (!impl.backend->NeedsReturnSubmission())
        {
            return impl.Release(image, nullptr);
        }
        auto begun = impl.presentQueue.Begin();
        if (auto* error = std::get_if<RhiError>(&begun))
        {
            return std::move(*error);
        }
        return impl.Return(image, std::get<CommandList>(begun));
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
        if (!impl.backend->NeedsReturnSubmission())
        {
            return impl.Release(image, &list);
        }
        return impl.Return(image, list);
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
            impl.RefreshImages();
        }
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return impl.owner.RememberFault(std::move(*error));
        }
        return result;
    }
}
