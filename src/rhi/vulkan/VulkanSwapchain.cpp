#include "VulkanSwapchain.h"
#include "VulkanSurfaceSupport.h"

#include <algorithm>
#include <cstdio>
#include <format>

namespace origo::rhi::vulkan
{
    namespace
    {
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

    WindowSwapchain::WindowSwapchain(Device& device, Surface& target, PresentMode mode)
        : owner(device), surface(target), presentMode(mode),
          nativeMode(mode == PresentMode::Mailbox ? VK_PRESENT_MODE_MAILBOX_KHR
                                                  : VK_PRESENT_MODE_FIFO_KHR),
          presentFences(device.presentFenceExtension != nullptr)
    {
    }

    WindowSwapchain::~WindowSwapchain()
    {
        if (owner.retainNative)
        {
            for (auto& generation : generations)
            {
                static_cast<void>(generation.native.release());
            }
            return;
        }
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

    std::optional<RhiError> WindowSwapchain::AddGeneration(const vulkan::SwapchainSupport& support,
                                                           Extent2D extent)
    {
        const auto* previous = currentUsable ? Current().native.get() : nullptr;
        auto created = vulkan::SwapchainGeneration::Create(owner.device, surface.surface, support,
                                                           {extent.width, extent.height},
                                                           nativeMode, presentFences, previous);
        // vkCreateSwapchainKHR retires the predecessor even when it fails.
        RetireCurrent();
        if (auto* error = std::get_if<RhiError>(&created))
        {
            if (error->backendCode && error->backendCode->value == VK_ERROR_DEVICE_LOST)
            {
                error->kind = RhiErrorKind::DeviceLost;
            }
            return std::move(*error);
        }
        Generation generation{
            nextGeneration,
            std::get<std::unique_ptr<vulkan::SwapchainGeneration>>(std::move(created))};
        const auto& native = *generation.native;
        const auto nativeExtent = native.GetExtent();
        const TextureDesc desc{nativeExtent.width, nativeExtent.height,
                               ToTextureFormat(support.format)};
        info = {{desc.width, desc.height},
                native.GetImageCount(),
                desc.format,
                presentMode,
                nextGeneration};
        ++nextGeneration;
        generations.push_back(std::move(generation));
        currentUsable = true;
        return {};
    }

    void WindowSwapchain::RetireCurrent()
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

    void WindowSwapchain::Release(size_t index, const char* reason)
    {
        const auto number = generations[index].number;
        generations.erase(generations.begin() + static_cast<std::ptrdiff_t>(index));
        const auto message = std::format("Released swapchain generation {}: {}\n", number, reason);
        std::fputs(message.c_str(), stderr);
    }

    void WindowSwapchain::ReleaseOlderThan(uint64_t generation, const char* reason)
    {
        while (!generations.empty() && generations.front().number < generation)
        {
            Release(0, reason);
        }
    }

    std::optional<RhiError> WindowSwapchain::Collect(uint64_t completed)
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
                        return Error("vkResetFences", "swapchain acquire fence", reset);
                    }
                    sync.fenceBusy = false;
                }
                else if (status != VK_NOT_READY)
                {
                    return Error("vkGetFenceStatus", "swapchain acquire fence", status);
                }
            }
        }
        FreeConsumedSemaphores(completed);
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
                    return Error("vkWaitForFences", "retired swapchain presents", result);
                }
            }
        }
        return {};
    }

    void WindowSwapchain::FreeConsumedSemaphores(uint64_t completed)
    {
        for (auto& sync : syncs)
        {
            if (sync.semaphoreBusy && sync.consumer && sync.consumer <= completed)
            {
                sync.semaphoreBusy = false;
            }
        }
    }

    std::optional<size_t> WindowSwapchain::FindFreeSync() const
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

    std::variant<size_t, RhiError> WindowSwapchain::TakeSync(detail::QueueProgress& progress)
    {
        if (const auto free = FindFreeSync())
        {
            return *free;
        }
        const bool unconfirmed = std::ranges::any_of(
            syncs, [&progress](const AcquireSync& sync)
            { return sync.semaphoreBusy && sync.consumer > progress.LastCompleted(); });
        if (unconfirmed)
        {
            if (auto error = progress.Poll())
            {
                return std::move(*error);
            }
            FreeConsumedSemaphores(progress.LastCompleted());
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
            return Error("vkCreateSemaphore", "swapchain acquire", result);
        }
        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkFence fence = VK_NULL_HANDLE;
        result = vkCreateFence(owner.device, &fenceInfo, nullptr, &fence);
        if (result != VK_SUCCESS)
        {
            vkDestroySemaphore(owner.device, semaphore, nullptr);
            return Error("vkCreateFence", "swapchain acquire", result);
        }
        syncs.push_back({semaphore, fence});
        return syncs.size() - 1;
    }

    std::variant<const detail::SubmissionSync*, RhiError>
    WindowSwapchain::PrepareSubmit(uint32_t index)
    {
        auto& native = *Current().native;
        if (const auto result = native.PreparePresent(index, kGraphicsWaitTimeoutNs);
            result != VK_SUCCESS)
        {
            return Error("vkWaitForFences", "previous present fence of the swapchain image",
                         result);
        }
        submissionSync.native = {syncs[activeSync].semaphore,
                                 native.GetImage(index).readyToPresent};
        return &submissionSync;
    }

    void WindowSwapchain::Submitted(uint32_t, uint64_t value)
    {
        syncs[activeSync].consumer = value;
    }

    std::unique_ptr<detail::TextureBackend> WindowSwapchain::BorrowImage(uint32_t index)
    {
        const auto& image = Current().native->GetImage(index);
        auto texture = std::make_unique<ColorImage>(owner);
        texture->image = image.image;
        texture->view = image.view;
        texture->borrowed = true;
        return texture;
    }

    std::optional<RhiError> WindowSwapchain::DrainPresentation(detail::QueueProgress& progress)
    {
        // An acquire that no submission waited for has no timeline point.
        for (const auto& sync : syncs)
        {
            if (sync.fenceBusy)
            {
                const auto result = vkWaitForFences(owner.device, 1, &sync.fence, VK_TRUE,
                                                    vulkan::kGraphicsWaitTimeoutNs);
                if (result != VK_SUCCESS)
                {
                    return Error("vkWaitForFences", "swapchain shutdown: acquire fence", result);
                }
            }
        }
        // Base WSI has no completion signal for the last present.
        auto idle = owner.Simulate(vulkan::FaultOperation::ShutdownIdleWait, "vkDeviceWaitIdle",
                                   "swapchain shutdown", progress.LastSubmitted());
        if (!idle)
        {
            idle = vkDeviceWaitIdle(owner.device);
        }
        if (*idle != VK_SUCCESS)
        {
            return Error("vkDeviceWaitIdle", "swapchain shutdown: device idle", *idle);
        }
        if (presentFences)
        {
            for (const auto& generation : generations)
            {
                const auto result =
                    generation.native->WaitForPresents(vulkan::kGraphicsWaitTimeoutNs);
                if (result != VK_SUCCESS)
                {
                    return Error("vkWaitForFences", "swapchain shutdown: present fences", result);
                }
            }
        }
        return {};
    }

    std::variant<detail::AcquiredIndex, AcquireStatus, RhiError>
    WindowSwapchain::Acquire(uint64_t timeoutNs, detail::QueueProgress& progress)
    {
        if (!currentUsable)
        {
            return AcquireStatus::OutOfDate;
        }
        if (auto error = Collect(progress.LastCompleted()))
        {
            return std::move(*error);
        }
        auto taken = TakeSync(progress);
        if (auto* error = std::get_if<RhiError>(&taken))
        {
            return std::move(*error);
        }
        const auto syncIndex = std::get<size_t>(taken);
        auto& sync = syncs[syncIndex];
        auto& generation = Current();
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
            return Error("vkAcquireNextImageKHR", "swapchain image", result);
        }
        sync.semaphoreBusy = true;
        sync.fenceBusy = true;
        sync.consumer = 0;
        if (!presentFences && generations.size() > 1 &&
            generation.native->GetImage(index).wasPresented)
        {
            sync.proves = generation.number;
        }
        activeSync = syncIndex;
        return detail::AcquiredIndex{index, result == VK_SUBOPTIMAL_KHR};
    }

    std::variant<PresentStatus, detail::NativeNotEnqueued, detail::NativePresentError, RhiError>
    WindowSwapchain::Present(uint32_t index, uint64_t point, detail::QueueProgress& progress)
    {
        if (auto error = Collect(progress.LastCompleted()))
        {
            return std::move(*error);
        }
        auto result = owner.Simulate(FaultOperation::Present, "vkQueuePresentKHR",
                                     "swapchain present", point);
        if (!result)
        {
            result = Current().native->Present(owner.graphics.queue, index);
        }
        if (IsDefinitelyNotEnqueued(*result))
        {
            return detail::NativeNotEnqueued{
                Error("vkQueuePresentKHR", "swapchain present", *result)};
        }
        if (!IsPresentEnqueued(*result))
        {
            return detail::NativePresentError{
                Error("vkQueuePresentKHR", "swapchain present", *result, true), false};
        }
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
            return detail::NativePresentError{
                Error("vkQueuePresentKHR", "swapchain present", *result), true};
        }
    }

    std::variant<RebuildStatus, RhiError> WindowSwapchain::Rebuild(Extent2D extent,
                                                                   detail::QueueProgress& progress)
    {
        constexpr const char* operation = "rebuild swapchain";
        if (!extent.width || !extent.height)
        {
            return RebuildStatus::Deferred;
        }
        auto probed = vulkan::ProbeSwapchain(owner.gpu, surface.surface, owner.adapterName);
        if (auto* error = std::get_if<RhiError>(&probed))
        {
            return std::move(*error);
        }
        const auto& support = std::get<vulkan::SwapchainSupport>(probed);
        if (!HasDrawableExtent(support.capabilities))
        {
            return RebuildStatus::Deferred;
        }
        if (presentMode == PresentMode::Mailbox && !support.mailbox)
        {
            return RhiError{operation, "the surface no longer supports MAILBOX", {}};
        }
        // No submitted batch may still write a generation while it is replaced (F6).
        auto waited = progress.Wait(progress.LastSubmitted(), vulkan::kGraphicsWaitTimeoutNs);
        if (auto* error = std::get_if<RhiError>(&waited))
        {
            return std::move(*error);
        }
        if (std::get<CompletionStatus>(waited) == CompletionStatus::Timeout)
        {
            return RhiError{"vkWaitSemaphores", "graphics completion before swapchain rebuild",
                            vulkan::Code(VK_TIMEOUT)};
        }
        if (auto error = AddGeneration(support, extent))
        {
            return std::move(*error);
        }
        // A failed collection leaves the new generation current; old ones wait for a later one.
        constexpr const char* collection = "swapchain rebuild collection";
        if (const auto result = owner.Simulate(FaultOperation::RebuildCollect, "vkWaitForFences",
                                               collection, progress.LastSubmitted()))
        {
            return Error("vkWaitForFences", collection, *result);
        }
        if (auto error = Collect(progress.LastCompleted()))
        {
            return std::move(*error);
        }
        return RebuildStatus::Rebuilt;
    }
    std::variant<std::unique_ptr<detail::SwapchainBackend>, RhiError>
    Device::CreateSwapchain(detail::SurfaceBackend& surface, const SwapchainDesc& desc)
    {
        constexpr const char* operation = "create swapchain";
        auto& target = static_cast<vulkan::Surface&>(surface);
        VkBool32 supported = VK_FALSE;
        if (const auto result = vkGetPhysicalDeviceSurfaceSupportKHR(gpu, graphics.familyIndex,
                                                                     target.surface, &supported);
            result != VK_SUCCESS)
        {
            return Error("vkGetPhysicalDeviceSurfaceSupportKHR", operation, result);
        }
        if (!supported)
        {
            return detail::UsageError(operation,
                                      "the present queue cannot present to this surface");
        }
        if (desc.presentMode == PresentMode::Mailbox && !presentFenceExtension)
        {
            return RhiError{
                operation,
                "MAILBOX needs present fences to release old generations, and this device has none",
                {}};
        }
        auto probed = vulkan::ProbeSwapchain(gpu, target.surface, adapterName);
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
        auto state = std::make_unique<WindowSwapchain>(*this, target, desc.presentMode);
        if (auto error = state->AddGeneration(support, desc.extent))
        {
            return std::move(*error);
        }
        return state;
    }

}
