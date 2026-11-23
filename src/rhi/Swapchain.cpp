#include "RhiState.h"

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

    Swapchain::State::State(Device::State& device, Queue& present, Surface::State& target,
                            std::unique_ptr<detail::SwapchainBackend> implementation)
        : owner(device), presentQueue(present), queue(*present.m_State), surface(target),
          backend(std::move(implementation))
    {
        RefreshImages();
        ++owner.liveChildren;
    }

    Swapchain::State::~State()
    {
        owner.CheckThread();
        // A remaining token would point at destroyed state.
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

    bool Swapchain::State::Holds(uint64_t acquisitionId, Stage stage) const
    {
        return outstanding && outstanding->held && outstanding->acquisitionId == acquisitionId &&
               outstanding->stage == stage;
    }

    std::optional<RhiError> Swapchain::State::CheckToken(const State* tokenOwner,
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

    detail::ResourceUse* Swapchain::State::Target()
    {
        return textures[outstanding->imageIndex].m_State.get();
    }

    void Swapchain::State::RefreshImages()
    {
        const auto info = backend->GetInfo();
        textures.clear();
        textures.reserve(info.imageCount);
        for (uint32_t index = 0; index < info.imageCount; ++index)
        {
            auto texture = std::make_shared<Texture::State>(
                owner, TextureDesc{info.extent.width, info.extent.height, info.format});
            texture->backend = backend->BorrowImage(index);
            texture->swapchainImage = true;
            textures.push_back(Texture(std::move(texture)));
        }
    }

    std::variant<const detail::SubmissionSync*, RhiError> Swapchain::State::PrepareSubmission()
    {
        auto result = backend->PrepareSubmit(outstanding->imageIndex);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return owner.RememberFault(std::move(*error));
        }
        return result;
    }

    PresentableImage Swapchain::State::Submitted(uint64_t value)
    {
        auto& image = *outstanding;
        backend->Submitted(image.imageIndex, value);
        image.stage = Stage::Presentable;
        image.point = value;
        textures[image.imageIndex].m_State->acquired = false;
        return PresentableImage(*this, image.acquisitionId, image.generation, image.imageIndex);
    }

    void Swapchain::State::Lose()
    {
        outstanding->held = false;
    }

    bool Swapchain::State::HasPendingImageUse() const
    {
        return outstanding && queue.pending &&
               queue.batches.back().swapchainTarget ==
                   textures[outstanding->imageIndex].m_State.get();
    }

    std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
    Swapchain::State::Release(AcquiredImage& image, CommandList* list)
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
        textures[outstanding->imageIndex].m_State->acquired = false;
        outstanding.reset();
        image.m_Owner = nullptr;
        return ReleasedImage{};
    }

    std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
    Swapchain::State::Return(AcquiredImage& image, CommandList& list)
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
        case Queue::State::SubmitOutcome::Enqueued:
            Queue::Detach(list);
            image.m_Owner = nullptr;
            return ReturnedImage{SyncPoint(queue.id, queue.submitted), Submitted(queue.submitted)};
        case Queue::State::SubmitOutcome::NotEnqueued:
            return CancelNotEnqueued{std::move(error), std::move(image), std::move(list)};
        case Queue::State::SubmitOutcome::Lost:
            Queue::Detach(list);
            image.m_Owner = nullptr;
            Lose();
            break;
        case Queue::State::SubmitOutcome::Unfinished:
            break;
        }
        return error;
    }

    std::optional<RhiError> Swapchain::State::Drain()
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

    RhiError Swapchain::State::DescribeShutdown(RhiError error) const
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

    Swapchain::Swapchain(std::unique_ptr<State> state) : m_State(std::move(state))
    {
    }
    Swapchain::Swapchain(Swapchain&&) noexcept = default;
    Swapchain::~Swapchain() = default;

    std::variant<Swapchain, RhiError> Swapchain::Create(Device& device, Queue& presentQueue,
                                                        Surface& surface, const SwapchainDesc& desc)
    {
        constexpr const char* operation = "create swapchain";
        auto& owner = *device.m_State;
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
        auto& target = *surface.m_State;
        if (&*target.instance != &*owner.instance)
        {
            return detail::UsageError(operation, "the surface comes from another instance");
        }
        auto created = owner.backend->CreateSwapchain(*target.backend, desc);
        if (auto* error = std::get_if<RhiError>(&created))
        {
            return owner.RememberFault(std::move(*error));
        }
        return Swapchain(std::make_unique<State>(
            owner, presentQueue, target,
            std::get<std::unique_ptr<detail::SwapchainBackend>>(std::move(created))));
    }

    std::optional<RhiError> Swapchain::Shutdown() &&
    {
        constexpr const char* operation = "swapchain shutdown";
        if (!m_State)
        {
            return detail::UsageError(operation, "no swapchain");
        }
        m_State->owner.CheckThread();
        if (m_State->outstanding && m_State->outstanding->held)
        {
            return detail::UsageError(operation, "present or return the outstanding image first");
        }
        if (m_State->HasPendingImageUse())
        {
            return detail::UsageError(operation, "a pending list uses a swapchain image");
        }
        auto state = std::move(m_State);
        if (auto error = state->Drain())
        {
            return state->DescribeShutdown(std::move(*error));
        }
        if (state->owner.fault)
        {
            return state->DescribeShutdown(*state->owner.fault);
        }
        if (state->outstanding)
        {
            return state->DescribeShutdown(
                detail::UsageError(operation, "an acquired image was never returned"));
        }
        return {};
    }

    SwapchainInfo Swapchain::GetInfo() const
    {
        m_State->owner.CheckThread();
        return m_State->backend->GetInfo();
    }

    std::variant<AcquiredImage, AcquireStatus, RhiError> Swapchain::Acquire(uint64_t timeoutNs)
    {
        auto& state = *m_State;
        state.owner.CheckThread();
        if (state.owner.fault)
        {
            return *state.owner.fault;
        }
        if (state.outstanding)
        {
            return detail::UsageError("acquire swapchain image",
                                      "present or return the outstanding image first");
        }
        auto acquired = state.backend->Acquire(timeoutNs, state.queue);
        if (auto* error = std::get_if<RhiError>(&acquired))
        {
            return state.owner.RememberFault(std::move(*error));
        }
        if (const auto* status = std::get_if<AcquireStatus>(&acquired))
        {
            return *status;
        }
        const auto [index, suboptimal] = std::get<detail::AcquiredIndex>(acquired);
        auto& texture = state.textures[index];
        texture.m_State->acquired = true;
        const auto generation = state.backend->GetInfo().generation;
        const auto id = nextAcquisitionId.fetch_add(1, std::memory_order_relaxed);
        state.outstanding = State::Outstanding{id, generation, index};
        return AcquiredImage(state, texture, id, generation, index, suboptimal);
    }

    std::variant<PresentStatus, PresentNotEnqueued, RhiError>
    Swapchain::Present(PresentableImage&& image)
    {
        auto& state = *m_State;
        if (auto error = state.CheckToken(image.m_Owner, image.m_AcquisitionId,
                                          State::Stage::Presentable, "present"))
        {
            return std::move(*error);
        }
        if (state.owner.fault)
        {
            return *state.owner.fault;
        }
        const auto& outstanding = *state.outstanding;
        auto result =
            state.backend->Present(outstanding.imageIndex, outstanding.point, state.queue);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return state.owner.RememberFault(std::move(*error));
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
                state.outstanding.reset();
            }
            else
            {
                state.Lose();
            }
            return state.owner.RememberFault(std::move(failed->error));
        }
        state.outstanding.reset();
        return std::get<PresentStatus>(result);
    }

    std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
    Swapchain::CancelAcquired(AcquiredImage&& image)
    {
        auto& state = *m_State;
        if (auto error = state.CheckToken(image.m_Owner, image.m_AcquisitionId,
                                          State::Stage::Acquired, "cancel acquired image"))
        {
            return std::move(*error);
        }
        if (state.owner.fault)
        {
            return *state.owner.fault;
        }
        if (!state.backend->NeedsReturnSubmission())
        {
            return state.Release(image, nullptr);
        }
        auto begun = state.presentQueue.Begin();
        if (auto* error = std::get_if<RhiError>(&begun))
        {
            return std::move(*error);
        }
        return state.Return(image, std::get<CommandList>(begun));
    }

    std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
    Swapchain::CancelAcquired(AcquiredImage&& image, CommandList&& list)
    {
        auto& state = *m_State;
        if (auto error = state.CheckToken(image.m_Owner, image.m_AcquisitionId,
                                          State::Stage::Acquired, "cancel acquired image"))
        {
            return std::move(*error);
        }
        if (state.owner.fault)
        {
            return *state.owner.fault;
        }
        if (!state.backend->NeedsReturnSubmission())
        {
            return state.Release(image, &list);
        }
        return state.Return(image, list);
    }

    std::variant<RebuildStatus, RhiError> Swapchain::Rebuild(Extent2D extent)
    {
        constexpr const char* operation = "rebuild swapchain";
        auto& state = *m_State;
        state.owner.CheckThread();
        if (state.owner.fault)
        {
            return *state.owner.fault;
        }
        if (state.outstanding)
        {
            return detail::UsageError(operation, "present or return the outstanding image first");
        }
        const auto generation = state.backend->GetInfo().generation;
        auto result = state.backend->Rebuild(extent, state.queue);
        // A native generation can change even if collecting older generations fails.
        if (state.backend->GetInfo().generation != generation)
        {
            state.RefreshImages();
        }
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return state.owner.RememberFault(std::move(*error));
        }
        return result;
    }
}
