#include "VulkanSwapchain.h"

#include "SurfaceSupport.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <format>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        constexpr std::array<float, 4> kReturnColor{0.0f, 0.0f, 0.0f, 1.0f};
        // Orders the first write after the acquire semaphore wait, which the submission places
        // at color attachment output.
        constexpr AccessScope kAcquireOrder{PipelineStage::ColorAttachmentOutput, Access::None};
        constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                          Access::ColorAttachmentWrite};
        constexpr AccessScope kNoAccess{PipelineStage::None, Access::None};
        std::atomic<uint64_t> nextAcquisitionId{1};

        TextureFormat ToTextureFormat(VkFormat format)
        {
            switch (format)
            {
            case VK_FORMAT_R8G8B8A8_SRGB:
                return TextureFormat::Rgba8Srgb;
            case VK_FORMAT_B8G8R8A8_UNORM:
                return TextureFormat::Bgra8Unorm;
            case VK_FORMAT_B8G8R8A8_SRGB:
                return TextureFormat::Bgra8Srgb;
            default:
                return TextureFormat::Rgba8Unorm;
            }
        }

        bool HasDrawableExtent(const VkSurfaceCapabilitiesKHR& capabilities)
        {
            return capabilities.currentExtent.width && capabilities.currentExtent.height &&
                   capabilities.maxImageExtent.width && capabilities.maxImageExtent.height;
        }
    }

    Swapchain::State::State(Device::State& device, Queue& present, Surface::State& target,
                            PresentMode mode)
        : owner(device), presentQueue(present), queue(*present.m_State), surface(target),
          presentMode(mode), nativeMode(mode == PresentMode::Mailbox ? VK_PRESENT_MODE_MAILBOX_KHR
                                                                     : VK_PRESENT_MODE_FIFO_KHR),
          presentFences(device.presentFenceExtension != nullptr)
    {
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
            owner.DisableFaults();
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
            // Retain the surface and instance as well as the device and swapchain.
            owner.RetainNativeUntilExit();
            for (auto& generation : generations)
            {
                static_cast<void>(generation.native.release());
            }
        }
        else
        {
            for (const auto& sync : syncs)
            {
                vkDestroyFence(owner.device, sync.fence, nullptr);
                vkDestroySemaphore(owner.device, sync.semaphore, nullptr);
            }
            while (!generations.empty())
            {
                Release(0, "shutdown");
            }
        }
        generations.clear();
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
            return vulkan::UsageError(operation,
                                      stage == Stage::Acquired
                                          ? "the image is not this swapchain's acquired image"
                                          : "the image is not this swapchain's presentable image");
        }
        return {};
    }

    vulkan::ResourceUse* Swapchain::State::Target()
    {
        return Current().textures[outstanding->imageIndex].m_State.get();
    }

    std::optional<RhiError> Swapchain::State::AddGeneration(const vulkan::SwapchainSupport& support,
                                                            Extent2D extent)
    {
        const auto* previous = currentUsable ? Current().native.get() : nullptr;
        auto created = vulkan::SwapchainGeneration::Create(owner.device, surface->surface, support,
                                                           {extent.width, extent.height},
                                                           nativeMode, presentFences, previous);
        // vkCreateSwapchainKHR retires the predecessor even when it fails.
        RetireCurrent();
        if (auto* error = std::get_if<RhiError>(&created))
        {
            if (error->backendCode == VK_ERROR_DEVICE_LOST)
            {
                return owner.Error(error->operation.c_str(), error->message.c_str(),
                                   VK_ERROR_DEVICE_LOST);
            }
            return std::move(*error);
        }
        Generation generation{
            nextGeneration,
            std::get<std::unique_ptr<vulkan::SwapchainGeneration>>(std::move(created)),
            {}};
        const auto& native = *generation.native;
        const auto nativeExtent = native.GetExtent();
        const TextureDesc desc{nativeExtent.width, nativeExtent.height,
                               ToTextureFormat(support.format)};
        generation.textures.reserve(native.GetImageCount());
        for (uint32_t index = 0; index < native.GetImageCount(); ++index)
        {
            const auto& image = native.GetImage(index);
            auto texture = std::make_shared<Texture::State>(owner, desc);
            texture->image = image.image;
            texture->view = image.view;
            texture->swapchainImage = true;
            generation.textures.push_back(Texture(std::move(texture)));
        }
        info = {{desc.width, desc.height},
                native.GetImageCount(),
                desc.format,
                presentMode,
                nextGeneration};
        ++nextGeneration;
        generations.push_back(std::move(generation));
        currentUsable = true;
        drained = false;
        return {};
    }

    void Swapchain::State::RetireCurrent()
    {
        if (!currentUsable)
        {
            return;
        }
        currentUsable = false;
        if (!Current().native->HasQueuedPresent())
        {
            // Nothing was presented from it, and the present queue is idle.
            Release(generations.size() - 1, "no queued present");
        }
    }

    void Swapchain::State::Release(size_t index, const char* reason)
    {
        const auto number = generations[index].number;
        generations.erase(generations.begin() + static_cast<std::ptrdiff_t>(index));
        const auto message = std::format("Released swapchain generation {}: {}\n", number, reason);
        std::fputs(message.c_str(), stderr);
    }

    void Swapchain::State::ReleaseOlderThan(uint64_t generation, const char* reason)
    {
        while (!generations.empty() && generations.front().number < generation)
        {
            Release(0, reason);
        }
    }

    std::optional<RhiError> Swapchain::State::Collect()
    {
        for (auto& sync : syncs)
        {
            if (sync.fenceBusy)
            {
                const auto status = vkGetFenceStatus(owner.device, sync.fence);
                if (status == VK_SUCCESS)
                {
                    if (sync.proves)
                    {
                        ReleaseOlderThan(sync.proves, "reacquire proof");
                        sync.proves = 0;
                    }
                    if (const auto reset = vkResetFences(owner.device, 1, &sync.fence);
                        reset != VK_SUCCESS)
                    {
                        return owner.Error("vkResetFences", "swapchain acquire fence", reset);
                    }
                    sync.fenceBusy = false;
                }
                else if (status != VK_NOT_READY)
                {
                    return owner.Error("vkGetFenceStatus", "swapchain acquire fence", status);
                }
            }
        }
        FreeConsumedSemaphores();
        if (presentFences)
        {
            // A retired generation is released once every present it queued has signaled.
            const size_t retired = generations.size() - (currentUsable ? 1 : 0);
            size_t index = 0;
            for (size_t checked = 0; checked < retired; ++checked)
            {
                const auto result = generations[index].native->WaitForPresents(0);
                if (result == VK_SUCCESS)
                {
                    Release(index, "present fences");
                }
                else if (result == VK_TIMEOUT)
                {
                    ++index;
                }
                else
                {
                    return owner.Error("vkWaitForFences", "retired swapchain presents", result);
                }
            }
        }
        return {};
    }

    void Swapchain::State::FreeConsumedSemaphores()
    {
        for (auto& sync : syncs)
        {
            if (sync.semaphoreBusy && sync.consumer && sync.consumer <= queue.completed)
            {
                sync.semaphoreBusy = false;
            }
        }
    }

    std::optional<size_t> Swapchain::State::FindFreeSync() const
    {
        for (size_t index = 0; index < syncs.size(); ++index)
        {
            if (!syncs[index].semaphoreBusy && !syncs[index].fenceBusy)
            {
                return index;
            }
        }
        return {};
    }

    std::variant<size_t, RhiError> Swapchain::State::TakeSync()
    {
        if (const auto free = FindFreeSync())
        {
            return *free;
        }
        const bool unconfirmed =
            std::ranges::any_of(syncs, [this](const AcquireSync& sync)
                                { return sync.semaphoreBusy && sync.consumer > queue.completed; });
        if (unconfirmed)
        {
            if (auto error = queue.Poll())
            {
                return std::move(*error);
            }
            FreeConsumedSemaphores();
            if (const auto free = FindFreeSync())
            {
                return *free;
            }
        }
        VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore semaphore = VK_NULL_HANDLE;
        auto result = vkCreateSemaphore(owner.device, &semaphoreInfo, nullptr, &semaphore);
        if (result != VK_SUCCESS)
        {
            return owner.Error("vkCreateSemaphore", "swapchain acquire", result);
        }
        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkFence fence = VK_NULL_HANDLE;
        result = vkCreateFence(owner.device, &fenceInfo, nullptr, &fence);
        if (result != VK_SUCCESS)
        {
            vkDestroySemaphore(owner.device, semaphore, nullptr);
            return owner.Error("vkCreateFence", "swapchain acquire", result);
        }
        syncs.push_back({semaphore, fence});
        return syncs.size() - 1;
    }

    std::variant<vulkan::PresentSync, RhiError> Swapchain::State::PrepareSubmission()
    {
        auto& native = *Current().native;
        const auto index = outstanding->imageIndex;
        if (const auto result = native.PreparePresent(index, vulkan::kGraphicsWaitTimeoutNs);
            result != VK_SUCCESS)
        {
            return owner.Error("vkWaitForFences", "previous present fence of the swapchain image",
                               result);
        }
        return vulkan::PresentSync{syncs[outstanding->sync].semaphore,
                                   native.GetImage(index).readyToPresent};
    }

    PresentableImage Swapchain::State::Submitted(uint64_t value)
    {
        auto& image = *outstanding;
        syncs[image.sync].consumer = value;
        image.stage = Stage::Presentable;
        image.point = value;
        Current().textures[image.imageIndex].m_State->acquired = false;
        return PresentableImage(*this, image.acquisitionId, image.generation, image.imageIndex);
    }

    void Swapchain::State::Lose()
    {
        outstanding->held = false;
    }

    std::variant<ReturnedImage, ReleasedImage, CancelNotEnqueued, RhiError>
    Swapchain::State::Return(AcquiredImage& image, CommandList& list)
    {
        if (!presentQueue.IsPending(list))
        {
            return vulkan::UsageError("cancel acquired image",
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
                                       kAcquireOrder, kColorWrite}))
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
        switch (queue.SubmitPending(std::get<vulkan::PresentSync>(sync), "swapchain image return",
                                    error))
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
            auto waited = queue.WaitNative(queue.submitted, vulkan::kGraphicsWaitTimeoutNs,
                                           vulkan::FaultOperation::ShutdownTimelineWait,
                                           "swapchain shutdown");
            if (auto* error = std::get_if<RhiError>(&waited))
            {
                return stop(std::move(*error));
            }
            if (std::get<CompletionStatus>(waited) == CompletionStatus::Timeout)
            {
                return stop(RhiError{"vkWaitSemaphores", "swapchain shutdown: graphics timeline",
                                     VK_TIMEOUT});
            }
        }
        // An acquire that no submission waited for has no timeline point.
        for (const auto& sync : syncs)
        {
            if (sync.fenceBusy)
            {
                const auto result = vkWaitForFences(owner.device, 1, &sync.fence, VK_TRUE,
                                                    vulkan::kGraphicsWaitTimeoutNs);
                if (result != VK_SUCCESS)
                {
                    return stop(owner.Error("vkWaitForFences", "swapchain shutdown: acquire fence",
                                            result));
                }
            }
        }
        // Base WSI has no completion signal for the last present.
        auto idle = owner.Simulate(vulkan::FaultOperation::ShutdownIdleWait, "vkDeviceWaitIdle",
                                   "swapchain shutdown", queue.submitted);
        if (!idle)
        {
            idle = vkDeviceWaitIdle(owner.device);
        }
        if (*idle != VK_SUCCESS)
        {
            return stop(owner.Error("vkDeviceWaitIdle", "swapchain shutdown: device idle", *idle));
        }
        if (presentFences)
        {
            for (const auto& generation : generations)
            {
                const auto result =
                    generation.native->WaitForPresents(vulkan::kGraphicsWaitTimeoutNs);
                if (result != VK_SUCCESS)
                {
                    return stop(owner.Error("vkWaitForFences", "swapchain shutdown: present fences",
                                            result));
                }
            }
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
            return vulkan::UsageError(operation, "the device was created without presentation");
        }
        if (&presentQueue != &owner.graphics)
        {
            return vulkan::UsageError(operation,
                                      "the present queue is not the device's graphics queue");
        }
        auto& target = *surface.m_State;
        if (&*target.instance != &*owner.instance)
        {
            return vulkan::UsageError(operation, "the surface comes from another instance");
        }
        VkBool32 supported = VK_FALSE;
        if (const auto result = vkGetPhysicalDeviceSurfaceSupportKHR(
                owner.gpu, presentQueue.m_State->familyIndex, target.surface, &supported);
            result != VK_SUCCESS)
        {
            return owner.Error("vkGetPhysicalDeviceSurfaceSupportKHR", operation, result);
        }
        if (!supported)
        {
            return vulkan::UsageError(operation,
                                      "the present queue cannot present to this surface");
        }
        if (desc.presentMode == PresentMode::Mailbox && !owner.presentFenceExtension)
        {
            return RhiError{
                operation,
                "MAILBOX needs present fences to release old generations, and this device has none",
                {}};
        }
        auto probed = vulkan::ProbeSwapchain(owner.gpu, target.surface, owner.adapter.name);
        if (auto* error = std::get_if<RhiError>(&probed))
        {
            return std::move(*error);
        }
        const auto& support = std::get<vulkan::SwapchainSupport>(probed);
        if (desc.presentMode == PresentMode::Mailbox && !support.mailbox)
        {
            return RhiError{operation, "the surface does not support MAILBOX", {}};
        }
        if (!HasDrawableExtent(support.capabilities) || !desc.extent.width || !desc.extent.height)
        {
            return RhiError{operation, "the window has no drawable extent", {}};
        }
        auto state = std::make_unique<State>(owner, presentQueue, target, desc.presentMode);
        if (auto error = state->AddGeneration(support, desc.extent))
        {
            return std::move(*error);
        }
        return Swapchain(std::move(state));
    }

    std::optional<RhiError> Swapchain::Shutdown() &&
    {
        constexpr const char* operation = "swapchain shutdown";
        if (!m_State)
        {
            return vulkan::UsageError(operation, "no swapchain");
        }
        m_State->owner.CheckThread();
        if (m_State->outstanding && m_State->outstanding->held)
        {
            return vulkan::UsageError(operation, "present or return the outstanding image first");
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
                vulkan::UsageError(operation, "an acquired image was never returned"));
        }
        return {};
    }

    SwapchainInfo Swapchain::GetInfo() const
    {
        m_State->owner.CheckThread();
        return m_State->info;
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
            return vulkan::UsageError("acquire swapchain image",
                                      "present or return the outstanding image first");
        }
        if (!state.currentUsable)
        {
            return AcquireStatus::OutOfDate;
        }
        if (auto error = state.Collect())
        {
            return std::move(*error);
        }
        auto taken = state.TakeSync();
        if (auto* error = std::get_if<RhiError>(&taken))
        {
            return std::move(*error);
        }
        const auto syncIndex = std::get<size_t>(taken);
        auto& sync = state.syncs[syncIndex];
        auto& generation = state.Current();
        uint32_t index = 0;
        const auto result =
            generation.native->Acquire(timeoutNs, sync.semaphore, sync.fence, index);
        switch (result)
        {
        case VK_SUCCESS:
        case VK_SUBOPTIMAL_KHR:
            break;
        case VK_TIMEOUT:
            return AcquireStatus::Timeout;
        case VK_NOT_READY:
            return AcquireStatus::NotReady;
        case VK_ERROR_OUT_OF_DATE_KHR:
            return AcquireStatus::OutOfDate;
        default:
            return state.owner.Error("vkAcquireNextImageKHR", "swapchain image", result);
        }
        sync.semaphoreBusy = true;
        sync.fenceBusy = true;
        sync.consumer = 0;
        if (!state.presentFences && state.generations.size() > 1 &&
            generation.native->GetImage(index).wasPresented)
        {
            sync.proves = generation.number;
        }
        auto& texture = generation.textures[index];
        texture.m_State->acquired = true;
        const auto id = nextAcquisitionId.fetch_add(1, std::memory_order_relaxed);
        state.outstanding = State::Outstanding{id, generation.number, index, syncIndex};
        return AcquiredImage(state, texture, id, generation.number, index,
                             result == VK_SUBOPTIMAL_KHR);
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
        if (auto error = state.Collect())
        {
            return std::move(*error);
        }
        const auto& outstanding = *state.outstanding;
        auto result = state.owner.Simulate(vulkan::FaultOperation::Present, "vkQueuePresentKHR",
                                           "swapchain present", outstanding.point);
        if (!result)
        {
            result = state.Current().native->Present(state.queue.queue, outstanding.imageIndex);
        }
        if (vulkan::IsDefinitelyNotEnqueued(*result))
        {
            return PresentNotEnqueued{
                state.owner.Error("vkQueuePresentKHR", "swapchain present", *result),
                std::move(image)};
        }
        image.m_Owner = nullptr;
        if (!vulkan::IsPresentEnqueued(*result))
        {
            // Whether the presentation engine took the image is unknown, so it stays outstanding.
            state.Lose();
            return state.owner.Error("vkQueuePresentKHR", "swapchain present", *result, true);
        }
        state.outstanding.reset();
        switch (*result)
        {
        case VK_SUCCESS:
            return PresentStatus::Presented;
        case VK_SUBOPTIMAL_KHR:
            return PresentStatus::Suboptimal;
        case VK_ERROR_OUT_OF_DATE_KHR:
            return PresentStatus::OutOfDate;
        default:
            // A lost surface still returned the image.
            return state.owner.Error("vkQueuePresentKHR", "swapchain present", *result);
        }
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
            return vulkan::UsageError(operation, "present or return the outstanding image first");
        }
        if (!extent.width || !extent.height)
        {
            return RebuildStatus::Deferred;
        }
        auto probed = vulkan::ProbeSwapchain(state.owner.gpu, state.surface->surface,
                                             state.owner.adapter.name);
        if (auto* error = std::get_if<RhiError>(&probed))
        {
            return std::move(*error);
        }
        const auto& support = std::get<vulkan::SwapchainSupport>(probed);
        if (!HasDrawableExtent(support.capabilities))
        {
            return RebuildStatus::Deferred;
        }
        if (state.presentMode == PresentMode::Mailbox && !support.mailbox)
        {
            return RhiError{operation, "the surface no longer supports MAILBOX", {}};
        }
        // No submitted batch may still write a generation while it is replaced (F6).
        auto waited = state.queue.Wait(state.queue.submitted, vulkan::kGraphicsWaitTimeoutNs);
        if (auto* error = std::get_if<RhiError>(&waited))
        {
            return std::move(*error);
        }
        if (std::get<CompletionStatus>(waited) == CompletionStatus::Timeout)
        {
            return RhiError{"vkWaitSemaphores", "graphics completion before swapchain rebuild",
                            VK_TIMEOUT};
        }
        if (auto error = state.AddGeneration(support, extent))
        {
            return std::move(*error);
        }
        if (auto error = state.Collect())
        {
            return std::move(*error);
        }
        return RebuildStatus::Rebuilt;
    }
}
