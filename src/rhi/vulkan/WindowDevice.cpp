#include <origo/rhi/WindowDevice.h>

#include "FaultPlan.h"
#include "SurfaceSupport.h"
#include "Swapchain.h"
#include "VulkanGraphics.h"
#include "VulkanInstance.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <format>
#if ORIGO_DEVELOPMENT_BUILD
#include <thread>
#endif
#include <utility>

namespace origo::rhi
{
    namespace
    {
        constexpr size_t kFrameSlotCount = 2;
        constexpr uint64_t kAcquireTimeoutNs = 50'000'000;
        constexpr auto kColorOutput = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        constexpr unsigned kQueueAttemptCount = 2;
        constexpr std::array<float, 4> kCleanupColor{0.0f, 0.0f, 0.0f, 1.0f};
        std::atomic<uint64_t> nextAcquisitionId{1};

        template <class Handle, class Info, class Create>
        std::optional<RhiError> CreateWindowObject(VkDevice device, const Info& info,
                                                   Handle& handle, Create create,
                                                   const char* operation, const char* context)
        {
            Handle created = VK_NULL_HANDLE;
            const VkResult result = create(device, &info, nullptr, &created);
            if (result != VK_SUCCESS)
            {
                return RhiError{operation, context, result};
            }
            handle = created;
            return {};
        }

        struct FrameSlot
        {
            VkCommandPool pool = VK_NULL_HANDLE;
            VkCommandBuffer clearCommands = VK_NULL_HANDLE;
            VkCommandBuffer cleanupCommands = VK_NULL_HANDLE;
            VkSemaphore acquired = VK_NULL_HANDLE;
            VkFence acquireFence = VK_NULL_HANDLE;
            uint64_t completion = 0;
        };

        enum class WindowBatchKind
        {
            Clear,
            Cleanup
        };

        struct PendingWindowFrame
        {
            AcquiredWindowImage image;
            size_t slotIndex;
            bool acquiredSuboptimal;
            uint64_t reservedValue = 0;
            bool clearRecorded = false;
            bool graphicsSubmitted = false;
        };

        bool IsDefinitelyNotEnqueued(VkResult result)
        {
            // Both queue submit and queue present guarantee no state change for these errors.
            return result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }

#if ORIGO_DEVELOPMENT_BUILD
        vulkan::FaultPlan MakeWindowFaultPlan(WindowFaultTest test)
        {
            using vulkan::FaultOperation;
            using vulkan::FaultPlan;
            switch (test)
            {
            case WindowFaultTest::None:
                return {};
            case WindowFaultTest::SubmitNotEnqueued:
                return FaultPlan{{FaultOperation::ClearSubmit, 2, VK_ERROR_OUT_OF_HOST_MEMORY}};
            case WindowFaultTest::CleanupNotEnqueued:
                return FaultPlan{{FaultOperation::CleanupSubmit, 1, VK_ERROR_OUT_OF_HOST_MEMORY}};
            case WindowFaultTest::CleanupExhausted:
                return FaultPlan{{FaultOperation::CleanupSubmit, 1, VK_ERROR_OUT_OF_HOST_MEMORY},
                                 {FaultOperation::CleanupSubmit, 2, VK_ERROR_OUT_OF_HOST_MEMORY}};
            case WindowFaultTest::PresentNotEnqueued:
                return FaultPlan{{FaultOperation::Present, 2, VK_ERROR_OUT_OF_HOST_MEMORY}};
            case WindowFaultTest::WaitTimeout:
                return FaultPlan{{FaultOperation::GraphicsWait, 2, VK_TIMEOUT}};
            case WindowFaultTest::WaitExhausted:
                return FaultPlan{{FaultOperation::GraphicsWait, 2, VK_TIMEOUT},
                                 {FaultOperation::GraphicsWait, 3, VK_TIMEOUT}};
            case WindowFaultTest::DeviceLost:
                return FaultPlan{{FaultOperation::ClearSubmit, 2, VK_ERROR_DEVICE_LOST}};
            case WindowFaultTest::ShutdownWaitTimeout:
                return FaultPlan{{FaultOperation::ShutdownTimelineWait, 1, VK_TIMEOUT}};
            case WindowFaultTest::ShutdownDeviceLost:
                return FaultPlan{{FaultOperation::ShutdownIdleWait, 1, VK_ERROR_DEVICE_LOST}};
            }
            return {};
        }
#endif

        template <class QueueCall>
        VkResult TryEnqueue(const char* operation, const char* context, uint64_t value,
                            QueueCall call)
        {
            auto result = call(1u);
            for (unsigned attempt = 2;
                 attempt <= kQueueAttemptCount && IsDefinitelyNotEnqueued(result); ++attempt)
            {
                const auto message = std::format(
                    "{}: {} definitely not enqueued (VkResult {}); retry {} at timeline {}\n",
                    operation, context, static_cast<int>(result), attempt, value);
                std::fputs(message.c_str(), stderr);
                result = call(attempt);
            }
            return result;
        }
    }

    struct WindowDevice::State
    {
        State(Instance::State& instanceOwner, Surface::State& surfaceOwner)
            : instance(instanceOwner), surfaceState(surfaceOwner), surface(surfaceOwner.surface)
        {
        }

        vulkan::Borrowed<Instance::State> instance;
        vulkan::Borrowed<Surface::State> surfaceState;
        VkSurfaceKHR surface;
        VkPhysicalDevice gpu = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkQueue queue = VK_NULL_HANDLE;
        std::unique_ptr<vulkan::Swapchain> swapchain;
        std::vector<std::unique_ptr<vulkan::Swapchain>> retiredSwapchains;
        uint64_t generation = 1;
        const char* presentFenceExtension = nullptr;
        VkSemaphore timeline = VK_NULL_HANDLE;
        AdapterInfo adapter;
        std::array<FrameSlot, kFrameSlotCount> slots;
        uint64_t submitted = 0;
        uint64_t completed = 0;
        std::optional<PendingWindowFrame> pending;
        bool failed = false;
        bool queueExecutionUnknown = false;
        bool drainedForShutdown = false;
#if ORIGO_DEVELOPMENT_BUILD
        vulkan::FaultPlan faults;
        std::thread::id ownerThread = std::this_thread::get_id();
#endif

        VkResult WaitForShutdownGraphics()
        {
#if ORIGO_DEVELOPMENT_BUILD
            if (auto result = faults.TryInject(vulkan::FaultOperation::ShutdownTimelineWait,
                                               "vkWaitSemaphores", "window shutdown", submitted, 1))
            {
                return *result;
            }
#endif
            return vulkan::WaitForGraphics(device, timeline, submitted);
        }

        VkResult WaitForShutdownIdle()
        {
#if ORIGO_DEVELOPMENT_BUILD
            if (auto result = faults.TryInject(vulkan::FaultOperation::ShutdownIdleWait,
                                               "vkDeviceWaitIdle", "window shutdown", submitted, 1))
            {
                return *result;
            }
#endif
            return vkDeviceWaitIdle(device);
        }

        std::optional<RhiError> DrainForShutdown()
        {
            if (queueExecutionUnknown)
            {
                return RhiError{"window shutdown", "queue execution unknown", {}};
            }
            if (submitted > completed)
            {
                const auto result = WaitForShutdownGraphics();
                if (result != VK_SUCCESS)
                {
                    return RhiError{"vkWaitSemaphores", "window shutdown: graphics timeline",
                                    result};
                }
                completed = submitted;
            }
            // An acquire not consumed by a submit has no timeline completion point.
            for (size_t index = 0; index < slots.size(); ++index)
            {
                const auto& slot = slots[index];
                if (slot.completion || (pending && pending->slotIndex == index))
                {
                    const auto result = vkWaitForFences(device, 1, &slot.acquireFence, VK_TRUE,
                                                        vulkan::kGraphicsWaitTimeoutNs);
                    if (result != VK_SUCCESS)
                    {
                        return RhiError{"vkWaitForFences", "window shutdown: acquire fence",
                                        result};
                    }
                }
            }
            if (submitted || pending)
            {
                // Base WSI has no separate fence for the last present.
                const auto result = WaitForShutdownIdle();
                if (result != VK_SUCCESS)
                {
                    return RhiError{"vkDeviceWaitIdle", "window shutdown: device idle", result};
                }
            }
            if (presentFenceExtension)
            {
                for (const auto& retired : retiredSwapchains)
                {
                    if (const auto result =
                            retired->WaitForPresents(vulkan::kGraphicsWaitTimeoutNs);
                        result != VK_SUCCESS)
                    {
                        return RhiError{"vkWaitForFences", "window shutdown: retired presents",
                                        result};
                    }
                }
                if (swapchain)
                {
                    if (const auto result =
                            swapchain->WaitForPresents(vulkan::kGraphicsWaitTimeoutNs);
                        result != VK_SUCCESS)
                    {
                        return RhiError{"vkWaitForFences", "window shutdown: current presents",
                                        result};
                    }
                }
            }
            drainedForShutdown = true;
            return {};
        }

        ~State()
        {
            ORIGO_DEV_ASSERT(ownerThread == std::this_thread::get_id());
            if (device)
            {
                // A failed explicit drain (including a simulation) is not permission to free
                // live objects. Only the real fallback result governs fault teardown.
#if ORIGO_DEVELOPMENT_BUILD
                faults.Disable();
#endif
                const auto error = drainedForShutdown ? std::nullopt : DrainForShutdown();
                if (error && error->backendCode != VK_ERROR_DEVICE_LOST)
                {
                    std::fprintf(stderr, "window teardown: completion unconfirmed (%s: %s)\n",
                                 error->operation.c_str(), error->message.c_str());
                    // Retain unconfirmed Vulkan objects until process exit.
                    swapchain.release();
                    for (auto& retired : retiredSwapchains)
                    {
                        retired.release();
                    }
                    // The surface and instance stay alive with them.
                    instance->retainUntilExit = true;
                    return;
                }
                for (const auto& slot : slots)
                {
                    vkDestroyFence(device, slot.acquireFence, nullptr);
                    vkDestroySemaphore(device, slot.acquired, nullptr);
                    vkDestroyCommandPool(device, slot.pool, nullptr);
                }
                vkDestroySemaphore(device, timeline, nullptr);
                retiredSwapchains.clear();
                swapchain.reset();
                vkDestroyDevice(device, nullptr);
            }
        }

        RhiError Stop(RhiError error)
        {
            failed = true;
            error.message += std::format("; last submitted timeline {}, last confirmed timeline {}",
                                         submitted, completed);
            if (pending)
            {
                const auto& image = pending->image;
                error.message += std::format(
                    "; unresolved acquisition {} (generation {}, image {}, {} timeline {})",
                    image.acquisitionId, image.generation, image.imageIndex,
                    pending->graphicsSubmitted ? "submitted"
                                               : "reserved but not confirmed submitted",
                    pending->reservedValue);
            }
            else
            {
                error.message += "; no unresolved acquisition";
            }
            return error;
        }

        VkResult WaitForCompletion(uint64_t value)
        {
            ORIGO_DEV_ASSERT(value != 0 && value <= submitted);
            if (value <= completed)
            {
                return VK_SUCCESS;
            }
            using Clock = std::chrono::steady_clock;
            using Nanoseconds = std::chrono::nanoseconds;
            const auto deadline = Clock::now() + Nanoseconds(vulkan::kGraphicsWaitTimeoutNs);
            const auto wait = [&]([[maybe_unused]] unsigned attempt, uint64_t timeoutNs)
            {
#if ORIGO_DEVELOPMENT_BUILD
                if (auto result =
                        faults.TryInject(vulkan::FaultOperation::GraphicsWait, "vkWaitSemaphores",
                                         "window graphics wait", value, attempt))
                {
                    return *result;
                }
#endif
                return vulkan::WaitForGraphics(device, timeline, value, timeoutNs);
            };
            auto result = wait(1, vulkan::kGraphicsWaitTimeoutNs / 2);
            if (result == VK_TIMEOUT)
            {
                const auto remaining =
                    std::chrono::duration_cast<Nanoseconds>(deadline - Clock::now()).count();
                if (remaining > 0)
                {
                    const auto message =
                        std::format("vkWaitSemaphores: timeout waiting for submitted timeline {} "
                                    "(VkResult {}); retry within deadline\n",
                                    value, static_cast<int>(result));
                    std::fputs(message.c_str(), stderr);
                    result = wait(2, static_cast<uint64_t>(remaining));
                }
            }
            if (result == VK_SUCCESS)
            {
                completed = value;
            }
            return result;
        }

        std::optional<RhiError> CreateFrameSlots(uint32_t queueFamilyIndex)
        {
            VkSemaphore createdTimeline = VK_NULL_HANDLE;
            const VkResult created = vulkan::CreateGraphicsTimeline(device, &createdTimeline);
            if (created != VK_SUCCESS)
            {
                return RhiError{"vkCreateSemaphore", "window graphics timeline", created};
            }
            timeline = createdTimeline;
            for (auto& slot : slots)
            {
                VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
                pool.queueFamilyIndex = queueFamilyIndex;
                if (auto error = CreateWindowObject(device, pool, slot.pool, vkCreateCommandPool,
                                                    "vkCreateCommandPool", "window frame slot"))
                {
                    return error;
                }
                VkCommandBufferAllocateInfo commands{
                    VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                commands.commandPool = slot.pool;
                commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                VkCommandBuffer buffers[2]{};
                commands.commandBufferCount = 2;
                const VkResult result = vkAllocateCommandBuffers(device, &commands, buffers);
                if (result != VK_SUCCESS)
                {
                    return RhiError{"vkAllocateCommandBuffers", "window frame slot", result};
                }
                slot.clearCommands = buffers[0];
                slot.cleanupCommands = buffers[1];
                VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                if (auto error =
                        CreateWindowObject(device, semaphore, slot.acquired, vkCreateSemaphore,
                                           "vkCreateSemaphore", "window frame acquire"))
                {
                    return error;
                }
                VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                if (auto error = CreateWindowObject(device, fence, slot.acquireFence, vkCreateFence,
                                                    "vkCreateFence", "window frame acquire"))
                {
                    return error;
                }
            }
            return {};
        }

        std::optional<RhiError> CollectRetiredSwapchains()
        {
            if (presentFenceExtension)
            {
                for (auto it = retiredSwapchains.begin(); it != retiredSwapchains.end();)
                {
                    const auto result = (*it)->WaitForPresents(0);
                    if (result == VK_SUCCESS)
                    {
                        it = retiredSwapchains.erase(it);
                    }
                    else if (result == VK_TIMEOUT)
                    {
                        ++it;
                    }
                    else
                    {
                        return RhiError{"vkWaitForFences", "retired swapchain present completion",
                                        result};
                    }
                }
            }
            return {};
        }

        std::variant<SwapchainRebuildStatus, RhiError> RebuildSwapchain(WindowExtent clientExtent)
        {
            if (!clientExtent.width || !clientExtent.height)
            {
                return SwapchainRebuildStatus::Deferred;
            }
            auto probed = vulkan::ProbeSwapchain(gpu, surface, adapter.name);
            if (auto* error = std::get_if<RhiError>(&probed))
            {
                return std::move(*error);
            }
            const auto& support = std::get<vulkan::SwapchainSupport>(probed);
            if (!support.capabilities.currentExtent.width ||
                !support.capabilities.currentExtent.height ||
                !support.capabilities.maxImageExtent.width ||
                !support.capabilities.maxImageExtent.height)
            {
                return SwapchainRebuildStatus::Deferred;
            }
            if (submitted)
            {
                const auto result = WaitForCompletion(submitted);
                if (result != VK_SUCCESS)
                {
                    return RhiError{
                        "vkWaitSemaphores",
                        std::format("graphics timeline {} before swapchain rebuild", submitted),
                        result};
                }
            }
            auto replacement = vulkan::Swapchain::Create(
                device, surface, support, {clientExtent.width, clientExtent.height},
                swapchain.get(), presentFenceExtension != nullptr);
            if (auto* error = std::get_if<RhiError>(&replacement))
            {
                // oldSwapchain may already be retired; never acquire from it again after an error.
                return std::move(*error);
            }
            if (swapchain->HasQueuedPresent())
            {
                retiredSwapchains.push_back(std::move(swapchain));
            }
            swapchain = std::get<std::unique_ptr<vulkan::Swapchain>>(std::move(replacement));
            ++generation;
            if (auto error = CollectRetiredSwapchains())
            {
                return *error;
            }
            return SwapchainRebuildStatus::Rebuilt;
        }

        std::variant<AcquiredWindowImage, WindowAcquireStatus, RhiError> AcquireImage()
        {
            if (auto error = CollectRetiredSwapchains())
            {
                return *error;
            }
            const auto slotIndex = static_cast<size_t>(submitted % slots.size());
            auto& slot = slots[slotIndex];
            if (slot.completion)
            {
                const VkResult result = WaitForCompletion(slot.completion);
                if (result != VK_SUCCESS)
                {
                    return RhiError{"vkWaitSemaphores",
                                    std::format("window graphics timeline {}", slot.completion),
                                    result};
                }
                const auto acquired = vkWaitForFences(device, 1, &slot.acquireFence, VK_TRUE,
                                                      vulkan::kGraphicsWaitTimeoutNs);
                if (acquired != VK_SUCCESS)
                {
                    return RhiError{"vkWaitForFences", "window frame acquire", acquired};
                }
                if (const auto reset = vkResetFences(device, 1, &slot.acquireFence);
                    reset != VK_SUCCESS)
                {
                    return RhiError{"vkResetFences", "window frame acquire", reset};
                }
                slot.completion = 0;
            }
            if (const auto reset = vkResetCommandPool(device, slot.pool, 0); reset != VK_SUCCESS)
            {
                return RhiError{"vkResetCommandPool", "window frame slot", reset};
            }
            uint32_t index = 0;
            const auto acquired =
                swapchain->Acquire(kAcquireTimeoutNs, slot.acquired, slot.acquireFence, index);
            if (acquired == VK_TIMEOUT || acquired == VK_NOT_READY)
            {
                return WindowAcquireStatus::Retry;
            }
            if (acquired == VK_ERROR_OUT_OF_DATE_KHR)
            {
                return WindowAcquireStatus::OutOfDate;
            }
            if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR)
            {
                return RhiError{"vkAcquireNextImageKHR", "window swapchain", acquired};
            }
            const AcquiredWindowImage acquiredImage{
                nextAcquisitionId.fetch_add(1, std::memory_order_relaxed), generation, index};
            pending.emplace(
                PendingWindowFrame{acquiredImage, slotIndex, acquired == VK_SUBOPTIMAL_KHR});
            const auto& image = swapchain->GetImage(index);
            if (!presentFenceExtension && !retiredSwapchains.empty() && image.wasPresented)
            {
                // A signaled reacquire fence proves the earlier present of this image finished.
                // Presents on this FIFO queue are processed in order, so older generations are done.
                const auto proof =
                    vkWaitForFences(device, 1, &slot.acquireFence, VK_TRUE, kAcquireTimeoutNs);
                if (proof == VK_SUCCESS)
                {
                    retiredSwapchains.clear();
                }
                else if (proof != VK_TIMEOUT)
                {
                    return RhiError{"vkWaitForFences", "reacquire proof for retired swapchains",
                                    proof};
                }
            }
            return acquiredImage;
        }

        std::optional<RhiError> RecordCommands(VkCommandBuffer commands, uint32_t index,
                                               const std::array<float, 4>& color,
                                               const char* operation)
        {
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (const auto result = vkBeginCommandBuffer(commands, &begin); result != VK_SUCCESS)
            {
                return RhiError{"vkBeginCommandBuffer", operation, result};
            }
            const auto& image = swapchain->GetImage(index);
            // Full-attachment clear discards old contents. Chain the layout transition after the
            // acquire semaphore wait at COLOR_ATTACHMENT_OUTPUT, even when discarding.
            vulkan::TransitionColorImage(commands, image.image, VK_IMAGE_LAYOUT_UNDEFINED,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, kColorOutput,
                                         VK_ACCESS_2_NONE, kColorOutput,
                                         VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            vulkan::RecordAttachmentClear(commands, image.view, swapchain->GetExtent(), color);
            vulkan::TransitionColorImage(
                commands, image.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, kColorOutput,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE);
            if (const auto result = vkEndCommandBuffer(commands); result != VK_SUCCESS)
            {
                return RhiError{"vkEndCommandBuffer", operation, result};
            }
            return {};
        }

        std::optional<RhiError> CheckPending(AcquiredWindowImage image, const char* operation) const
        {
            if (failed)
            {
                return RhiError{operation, "the window presentation path has stopped", {}};
            }
            if (!pending || pending->image != image)
            {
                return RhiError{operation, "the acquired image is not the outstanding image", {}};
            }
            return {};
        }

        std::variant<uint64_t, RhiError> RecordClear(const std::array<float, 4>& color)
        {
            auto& frame = *pending;
            frame.reservedValue = submitted + 1;
            if (auto error = RecordCommands(slots[frame.slotIndex].clearCommands,
                                            frame.image.imageIndex, color, "window clear"))
            {
                return std::move(*error);
            }
            frame.clearRecorded = true;
            return frame.reservedValue;
        }

        std::variant<WindowFrame, RhiError> CancelPending()
        {
            auto& frame = *pending;
            // Invalidate the clear without resetting the pool shared with cleanup. Slot reuse
            // waits for the cleanup's actual timeline signal before resetting either buffer.
            frame.clearRecorded = false;
            if (!frame.reservedValue)
            {
                frame.reservedValue = submitted + 1;
            }
            const auto commands = slots[frame.slotIndex].cleanupCommands;
            if (auto error = RecordCommands(commands, frame.image.imageIndex, kCleanupColor,
                                            "window cleanup"))
            {
                return std::move(*error);
            }
            return SubmitPending(commands, WindowBatchKind::Cleanup);
        }

        VkResult SubmitWindowGraphics(VkCommandBuffer commands, vulkan::PresentSync sync,
                                      uint64_t value, [[maybe_unused]] WindowBatchKind batch,
                                      [[maybe_unused]] const char* context,
                                      [[maybe_unused]] unsigned attempt)
        {
#if ORIGO_DEVELOPMENT_BUILD
            const auto operation = batch == WindowBatchKind::Clear
                                       ? vulkan::FaultOperation::ClearSubmit
                                       : vulkan::FaultOperation::CleanupSubmit;
            if (auto result =
                    faults.TryInject(operation, "vkQueueSubmit2", context, value, attempt))
            {
                return *result;
            }
#endif
            return vulkan::SubmitGraphics(queue, commands, timeline, value, sync);
        }

        VkResult PresentWindowImage(uint32_t imageIndex, [[maybe_unused]] const char* context,
                                    [[maybe_unused]] uint64_t value,
                                    [[maybe_unused]] unsigned attempt)
        {
#if ORIGO_DEVELOPMENT_BUILD
            if (auto result = faults.TryInject(vulkan::FaultOperation::Present, "vkQueuePresentKHR",
                                               context, value, attempt))
            {
                return *result;
            }
#endif
            return swapchain->Present(queue, imageIndex);
        }

        std::variant<WindowFrame, RhiError> SubmitPending(VkCommandBuffer commands,
                                                          WindowBatchKind batch)
        {
            auto& frame = *pending;
            auto& slot = slots[frame.slotIndex];
            const auto index = frame.image.imageIndex;
            const auto frameKind =
                batch == WindowBatchKind::Cleanup ? "window cleanup" : "window clear";
            if (const auto ready = swapchain->PreparePresent(index, vulkan::kGraphicsWaitTimeoutNs);
                ready != VK_SUCCESS)
            {
                return RhiError{"prepare present", frameKind, ready};
            }
            const vulkan::PresentSync sync{slot.acquired,
                                           swapchain->GetImage(index).readyToPresent};
            const auto next = frame.reservedValue;
            const auto queued = TryEnqueue(
                "vkQueueSubmit2", frameKind, next, [&](unsigned attempt)
                { return SubmitWindowGraphics(commands, sync, next, batch, frameKind, attempt); });
            if (queued != VK_SUCCESS)
            {
                if (IsDefinitelyNotEnqueued(queued) && batch == WindowBatchKind::Clear)
                {
                    // The original batch cannot run. Return the same image with the same value.
                    auto cleanup = CancelPending();
                    if (auto* error = std::get_if<RhiError>(&cleanup))
                    {
                        error->message +=
                            std::format("; clear submit retry exhausted (VkResult {})",
                                        static_cast<int>(queued));
                        return std::move(*error);
                    }
                    return RhiError{
                        "vkQueueSubmit2",
                        std::format(
                            "clear retry exhausted; image {} returned by cleanup at timeline {}",
                            index, next),
                        queued};
                }
                queueExecutionUnknown =
                    !IsDefinitelyNotEnqueued(queued) && queued != VK_ERROR_DEVICE_LOST;
                return RhiError{"vkQueueSubmit2", std::format("{} for image {}", frameKind, index),
                                queued};
            }
            submitted = next;
            slot.completion = next;
            frame.graphicsSubmitted = true;

            const bool acquiredSuboptimal = frame.acquiredSuboptimal;
            const auto presented =
                TryEnqueue("vkQueuePresentKHR", frameKind, next, [&](unsigned attempt)
                           { return PresentWindowImage(index, frameKind, next, attempt); });
            if (vulkan::IsPresentEnqueued(presented))
            {
                pending.reset();
            }
            else
            {
                queueExecutionUnknown =
                    !IsDefinitelyNotEnqueued(presented) && presented != VK_ERROR_DEVICE_LOST;
            }
            if (presented == VK_ERROR_OUT_OF_DATE_KHR)
            {
                return WindowFrame{WindowFrameStatus::OutOfDate, next};
            }
            if (presented != VK_SUCCESS && presented != VK_SUBOPTIMAL_KHR)
            {
                return RhiError{
                    "vkQueuePresentKHR",
                    std::format("{} for image {} (submitted timeline {})", frameKind, index, next),
                    presented};
            }
            const auto status = acquiredSuboptimal || presented == VK_SUBOPTIMAL_KHR
                                    ? WindowFrameStatus::Suboptimal
                                    : WindowFrameStatus::Presented;
            return WindowFrame{status, next};
        }
    };

    WindowDevice::WindowDevice(std::unique_ptr<State> state) : m_State(std::move(state))
    {
    }
    WindowDevice::WindowDevice(WindowDevice&&) noexcept = default;
    WindowDevice::~WindowDevice() = default;

    std::optional<RhiError> WindowDevice::Shutdown() &&
    {
        auto state = std::move(m_State);
        ORIGO_DEV_ASSERT(state->ownerThread == std::this_thread::get_id());
        if (state->failed || state->pending)
        {
            return state->Stop(
                RhiError{"window shutdown", "presentation stopped or image still outstanding", {}});
        }
        if (auto error = state->DrainForShutdown())
        {
            return state->Stop(std::move(*error));
        }
        return {};
    }

    const AdapterInfo& WindowDevice::GetAdapterInfo() const
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        return m_State->adapter;
    }

    SwapchainInfo WindowDevice::GetSwapchainInfo() const
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        const auto& swapchain = *m_State->swapchain;
        const auto extent = swapchain.GetExtent();
        return {{extent.width, extent.height},
                swapchain.GetImageCount(),
                swapchain.GetFormatName(),
                m_State->generation,
                m_State->retiredSwapchains.size(),
                m_State->presentFenceExtension ? m_State->presentFenceExtension : ""};
    }

    std::variant<SwapchainRebuildStatus, RhiError>
    WindowDevice::RebuildSwapchain(WindowExtent clientExtent)
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        if (m_State->failed)
        {
            return RhiError{"rebuild swapchain", "the window presentation path has stopped", {}};
        }
        if (m_State->pending)
        {
            return RhiError{
                "rebuild swapchain", "return the outstanding image before rebuilding", {}};
        }
        auto result = m_State->RebuildSwapchain(clientExtent);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return m_State->Stop(std::move(*error));
        }
        return result;
    }

    std::variant<AcquiredWindowImage, WindowAcquireStatus, RhiError> WindowDevice::AcquireImage()
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        if (m_State->failed)
        {
            return RhiError{"acquire window image", "the window presentation path has stopped", {}};
        }
        if (m_State->pending)
        {
            return RhiError{"acquire window image",
                            "return the outstanding image before acquiring another",
                            {}};
        }
        auto acquired = m_State->AcquireImage();
        if (auto* error = std::get_if<RhiError>(&acquired))
        {
            return m_State->Stop(std::move(*error));
        }
        return acquired;
    }

    std::variant<uint64_t, RhiError> WindowDevice::RecordClear(AcquiredWindowImage image,
                                                               const std::array<float, 4>& color)
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        if (auto error = m_State->CheckPending(image, "record clear"))
        {
            return std::move(*error);
        }
        if (m_State->pending->reservedValue)
        {
            return RhiError{"record clear", "a batch has already been prepared for this image", {}};
        }
        auto result = m_State->RecordClear(color);
        if (auto* error = std::get_if<RhiError>(&result);
            error && error->backendCode == VK_ERROR_DEVICE_LOST)
        {
            // Other recording failures leave the image cancellable with its reserved value.
            return m_State->Stop(std::move(*error));
        }
        return result;
    }

    std::variant<WindowFrame, RhiError> WindowDevice::SubmitAndPresent(AcquiredWindowImage image)
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        if (auto error = m_State->CheckPending(image, "submit window clear"))
        {
            return std::move(*error);
        }
        if (!m_State->pending->clearRecorded)
        {
            return RhiError{"submit window clear", "the clear batch has not been recorded", {}};
        }
        const auto commands = m_State->slots[m_State->pending->slotIndex].clearCommands;
        auto result = m_State->SubmitPending(commands, WindowBatchKind::Clear);
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return m_State->Stop(std::move(*error));
        }
        return result;
    }

    std::variant<WindowFrame, RhiError> WindowDevice::CancelAcquired(AcquiredWindowImage image)
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        if (auto error = m_State->CheckPending(image, "cancel acquired image"))
        {
            return std::move(*error);
        }
        auto result = m_State->CancelPending();
        if (auto* error = std::get_if<RhiError>(&result))
        {
            return m_State->Stop(std::move(*error));
        }
        return result;
    }

    std::optional<RhiError> WindowDevice::WaitForSubmittedGraphics(uint64_t value)
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        if (!value || value > m_State->submitted)
        {
            return RhiError{"wait for window graphics",
                            "the requested timeline value has not been submitted",
                            {}};
        }
        if (m_State->failed)
        {
            return RhiError{
                "wait for window graphics", "the window presentation path has stopped", {}};
        }
        if (const auto result = m_State->WaitForCompletion(value); result != VK_SUCCESS)
        {
            return m_State->Stop(RhiError{
                "vkWaitSemaphores", std::format("window graphics timeline {}", value), result});
        }
        return {};
    }

    std::variant<WindowDevice, AdapterRejection, RhiError>
    WindowDevice::Create(Instance& instance, Surface& surface, const AdapterId& adapter,
                         WindowExtent clientExtent, WindowFaultTest faultTest)
    {
#if !ORIGO_DEVELOPMENT_BUILD
        if (faultTest != WindowFaultTest::None)
        {
            return RhiError{"window device", "fault simulation requires a development build", {}};
        }
#endif
        auto& instanceOwner = *instance.m_State;
        auto& surfaceOwner = *surface.m_State;
        ORIGO_DEV_ASSERT(instanceOwner.ownerThread == std::this_thread::get_id());
        ORIGO_DEV_ASSERT(&*surfaceOwner.instance == &instanceOwner);
        auto found = instanceOwner.FindAdapter(adapter);
        if (auto* error = std::get_if<RhiError>(&found))
        {
            return std::move(*error);
        }
        const auto& gpu = std::get<vulkan::PhysicalAdapter>(found);
        // Enumeration keeps no presentation setup. Probe again for the queue family, swapchain
        // support and present fences, which may also have changed with the window since then.
        AdapterRejection rejection;
        const auto probed = vulkan::ProbePresentation(gpu, surfaceOwner.surface,
                                                      instanceOwner.extensions, rejection.reasons);
        if (const auto* error = std::get_if<RhiError>(&probed))
        {
            return *error;
        }
        const auto* setup = std::get_if<vulkan::PresentationSetup>(&probed);
        if (!setup)
        {
            return rejection;
        }

        auto state = std::make_unique<State>(instanceOwner, surfaceOwner);
#if ORIGO_DEVELOPMENT_BUILD
        state->faults = MakeWindowFaultPlan(faultTest);
#endif
        state->presentFenceExtension = setup->presentFenceExtension;
        const char* deviceExtensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME,
                                          state->presentFenceExtension};
        VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
        maintenance.swapchainMaintenance1 = VK_TRUE;
        auto logical = vulkan::CreateGraphicsDevice(
            gpu, setup->queueFamilyIndex,
            std::span(deviceExtensions, state->presentFenceExtension ? 2u : 1u),
            state->presentFenceExtension ? &maintenance : nullptr);
        if (auto* error = std::get_if<RhiError>(&logical))
        {
            return std::move(*error);
        }
        state->gpu = gpu.handle;
        state->device = std::get<VkDevice>(logical);
        vkGetDeviceQueue(state->device, setup->queueFamilyIndex, 0, &state->queue);
        if (!state->queue)
        {
            return RhiError{"vkGetDeviceQueue", "no window graphics queue returned", {}};
        }
        state->adapter = gpu.info;
        auto swapchain =
            vulkan::Swapchain::Create(state->device, state->surface, setup->swapchain,
                                      {clientExtent.width, clientExtent.height}, nullptr,
                                      state->presentFenceExtension != nullptr);
        if (auto* error = std::get_if<RhiError>(&swapchain))
        {
            return std::move(*error);
        }
        state->swapchain = std::get<std::unique_ptr<vulkan::Swapchain>>(std::move(swapchain));
        if (auto error = state->CreateFrameSlots(setup->queueFamilyIndex))
        {
            return std::move(*error);
        }
        return WindowDevice(std::move(state));
    }
}
