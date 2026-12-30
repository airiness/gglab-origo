#include "VulkanSwapchain.h"

#include "VulkanDevice.h"
#include "VulkanInstance.h"
#include "VulkanResources.h"
#include "VulkanResults.h"
#include "VulkanSurfaceSupport.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>

namespace origo::rhi::vulkan
{
    namespace
    {
        template <class Describe>
        auto DescribeResult(detail::QueueProgress& progress, VkResult result, Describe describe)
        {
            try
            {
                return describe();
            }
            catch (...)
            {
                if (result == VK_ERROR_DEVICE_LOST)
                {
                    progress.ConfirmDeviceLoss();
                }
                throw;
            }
        }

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

        void RecordReturn(detail::CommandStorage& commands, detail::TextureBackend& texture,
                          const TextureDesc& desc)
        {
            constexpr std::array<float, 4> kReturnColor{0.0f, 0.0f, 0.0f, 1.0f};
            constexpr AccessScope kNoAccess{PipelineStage::None, Access::None};
            constexpr AccessScope kColorWrite{PipelineStage::ColorAttachmentOutput,
                                              Access::ColorAttachmentWrite};
            commands.Barrier(texture, {ImageLayout::Undefined, ImageLayout::ColorAttachment,
                                       kNoAccess, kColorWrite});
            commands.BeginRendering(texture, desc, {.clearColor = kReturnColor});
            commands.EndRendering();
            commands.Barrier(texture, {ImageLayout::ColorAttachment, ImageLayout::Present,
                                       kColorWrite, kNoAccess});
        }
    }

    // Device features stay fixed, but surface modes can change between generations.
    std::optional<RhiError>
    WindowSwapchain::PresentConfig::CheckSurface(const SwapchainSupport& support,
                                                 bool rebuilding) const
    {
        if ((mode == PresentMode::Mailbox && !support.mailbox) ||
            (mode == PresentMode::Immediate && !support.immediate))
        {
            return RhiError{rebuilding ? "rebuild swapchain" : "create swapchain",
                            std::format("the surface {} {}",
                                        rebuilding ? "no longer supports" : "does not support",
                                        name)};
        }
        return {};
    }

    WindowSwapchain::WindowSwapchain(Device& device, Surface& target, PresentConfig config)
        : owner(device), surface(target), present(config),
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
        auto created = vulkan::SwapchainGeneration::Create(
            owner.device, surface.surface, support, {extent.width, extent.height},
            present.nativeMode, presentFences, previous);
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
                present.mode,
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
        RetireImageBorrows(Current().number);
        if (!Current().native->HasQueuedPresent())
        {
            // Nothing was presented from it, and the present queue is idle.
            Release(generations.size() - 1, "no queued present");
        }
    }

    void WindowSwapchain::Release(size_t index, const char* reason)
    {
        const auto number = generations[index].number;
        ReleaseImageBorrows(number);
        generations.erase(generations.begin() + static_cast<std::ptrdiff_t>(index));
        std::fprintf(stderr, "Released swapchain generation %llu: %s\n",
                     static_cast<unsigned long long>(number), reason);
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
        if (const auto result = native.PreparePresent(index, detail::kGraphicsWaitTimeoutNs);
            result != VK_SUCCESS)
        {
            return Error("vkWaitForFences", "previous present fence of the swapchain image",
                         result);
        }
        submissionSync.acquired = syncs[activeSync].semaphore;
        submissionSync.ready = native.GetImage(index).readyToPresent;
        return &submissionSync;
    }

    void WindowSwapchain::Submitted(uint32_t, uint64_t value)
    {
        syncs[activeSync].consumer = value;
    }

    detail::RecordReturnCommands WindowSwapchain::GetReturnRecorder() const
    {
        return RecordReturn;
    }

    std::unique_ptr<detail::TextureBackend> WindowSwapchain::BorrowImage(uint32_t index)
    {
        const auto& image = Current().native->GetImage(index);
        auto texture = std::make_unique<Image>(owner);
        texture->image = image.image;
        texture->borrowedView = image.view;
        texture->borrowed = true;
        return texture;
    }

    std::optional<RhiError> WindowSwapchain::DrainPresentation(detail::QueueProgress& progress)
    {
        return WaitForPresentation(progress, "swapchain shutdown");
    }

    std::optional<RhiError> WindowSwapchain::WaitForPresentation(detail::QueueProgress& progress,
                                                                 const char* context)
    {
        const auto failure = [&](const char* operation, const char* wait, VkResult result)
        {
            return DescribeResult(progress, result,
                                  [&]
                                  {
                                      auto error = Error(operation, context, result);
                                      error.message += wait;
                                      return error;
                                  });
        };
        // An acquire that no submission waited for has no timeline point.
        for (const auto& sync : syncs)
        {
            if (sync.fenceBusy)
            {
                const auto result = vkWaitForFences(owner.device, 1, &sync.fence, VK_TRUE,
                                                    detail::kGraphicsWaitTimeoutNs);
                if (result != VK_SUCCESS)
                {
                    return failure("vkWaitForFences", ": acquire fence", result);
                }
            }
        }
        // Base WSI has no completion signal for the last present.
        if (const auto result = vkDeviceWaitIdle(owner.device); result != VK_SUCCESS)
        {
            return failure("vkDeviceWaitIdle", ": device idle", result);
        }
        if (presentFences)
        {
            for (const auto& generation : generations)
            {
                const auto result =
                    generation.native->WaitForPresents(detail::kGraphicsWaitTimeoutNs);
                if (result != VK_SUCCESS)
                {
                    return failure("vkWaitForFences", ": present fences", result);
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

    detail::NativePresentResult WindowSwapchain::Present(uint32_t index,
                                                         detail::QueueProgress& progress,
                                                         detail::SubmitState& disposition)
    {
        if (auto error = Collect(progress.LastCompleted()))
        {
            return std::move(*error);
        }
        const auto result = Current().native->Present(owner.graphics.queue, index);
        return ClassifyPresent(result, disposition);
    }

    std::variant<RebuildStatus, RhiError> WindowSwapchain::Rebuild(Extent2D extent,
                                                                   detail::QueueProgress& progress)
    {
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
        if (auto error = present.CheckSurface(support, true))
        {
            return std::move(*error);
        }
        const bool serial = surface.replacement == SwapchainReplacement::Serial && currentUsable;
        if (serial && !presentFences && Current().native->HasQueuedPresent())
        {
            // Serial replacement cannot obtain the FIFO reacquire proof from a successor.
            // The final shutdown wait does not authorize retiring a live generation here.
            return RhiError{"rebuild swapchain",
                            "serial replacement after a queued present requires a present fence"};
        }
        // No submitted batch may still write a generation while it is replaced (F6).
        auto waited = progress.Wait(progress.LastSubmitted(), detail::kGraphicsWaitTimeoutNs);
        if (auto* error = std::get_if<RhiError>(&waited))
        {
            return std::move(*error);
        }
        if (std::get<CompletionStatus>(waited) == CompletionStatus::Timeout)
        {
            return RhiError{"vkWaitSemaphores", "graphics completion before swapchain rebuild",
                            vulkan::Code(VK_TIMEOUT)};
        }
        if (serial)
        {
            // A graphics point alone does not settle acquire signals or presentation waits.
            // Preserve the chain and its borrows on every failure before retirement.
            if (auto error = WaitForPresentation(progress, "swapchain rebuild"))
            {
                return std::move(*error);
            }
            RetireCurrent();
            if (presentFences)
            {
                ReleaseOlderThan(nextGeneration, "present fences");
            }
            // No predecessor remains. If creation fails, Acquire reports OutOfDate until
            // another rebuild succeeds. The last published generation is not reused.
        }
        if (auto error = AddGeneration(support, extent))
        {
            return std::move(*error);
        }
        // A failed collection leaves the new generation current; old ones wait for a later one.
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
        WindowSwapchain::PresentConfig present;
        switch (desc.presentMode)
        {
        case PresentMode::Fifo:
            present = {PresentMode::Fifo, VK_PRESENT_MODE_FIFO_KHR, "FIFO"};
            break;
        case PresentMode::Mailbox:
            present = {PresentMode::Mailbox, VK_PRESENT_MODE_MAILBOX_KHR, "MAILBOX"};
            break;
        case PresentMode::Immediate:
            present = {PresentMode::Immediate, VK_PRESENT_MODE_IMMEDIATE_KHR, "IMMEDIATE"};
            break;
        default:
            return detail::UsageError(operation, "unknown present mode");
        }
        // Only FIFO can retire older generations by reacquiring a later image.
        if (present.mode != PresentMode::Fifo && !presentFenceExtension)
        {
            return RhiError{operation, std::format("{} needs present fences to release old "
                                                   "generations, and this device has none",
                                                   present.name)};
        }
        auto probed = vulkan::ProbeSwapchain(gpu, target.surface, adapterName);
        if (auto* error = std::get_if<RhiError>(&probed))
        {
            return std::move(*error);
        }
        const auto& support = std::get<vulkan::SwapchainSupport>(probed);
        if (auto error = present.CheckSurface(support, false))
        {
            return std::move(*error);
        }
        if (!HasDrawableExtent(support.capabilities) || !desc.extent.width || !desc.extent.height)
        {
            return RhiError{operation, "the window has no drawable extent", {}};
        }
        auto state = std::make_unique<WindowSwapchain>(*this, target, present);
        if (auto error = state->AddGeneration(support, desc.extent))
        {
            return std::move(*error);
        }
        return state;
    }

}
