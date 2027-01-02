#include "VulkanCommandList.h"
#include "VulkanDevice.h"
#include "VulkanInstance.h"
#include "VulkanPresentation.h"
#include "VulkanSurfaceSupport.h"

#include <origo/core/Platform.h>
#if ORIGO_PLATFORM(WINDOWS)
#include <origo/rhi/test/AllocationCounter.h>
#endif
#include <origo/core/Require.h>
#include <origo/rhi/test/ResultTestSupport.h>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

// Only this executable supplies these loader symbols. Exercise the real surface probe, creation,
// rebuild and collection without relying on a driver to lose a mode or delay a particular fence.
namespace
{
    using namespace origo::rhi;
    using origo::core::Require;
    using tests::Take;

    constexpr Extent2D kExtent{640, 360};
    constexpr auto kImmediate = VK_PRESENT_MODE_IMMEDIATE_KHR;
    constexpr auto kMailbox = VK_PRESENT_MODE_MAILBOX_KHR;
    constexpr auto kFifo = VK_PRESENT_MODE_FIFO_KHR;

    struct SurfaceState
    {
        bool swapchain = true;
        VkQueueFlags queueFlags = VK_QUEUE_GRAPHICS_BIT;
        VkResult supportResult = VK_SUCCESS;
        std::vector<VkPresentModeKHR> modes{kFifo};
        VkResult queryResult = VK_SUCCESS;
        VkExtent2D extent{kExtent.width, kExtent.height};
        std::vector<VkPresentModeKHR> created;
        std::vector<uintptr_t> destroyed;
        std::vector<uintptr_t> predecessors;
        std::vector<size_t> destroyedAtCreate;
        std::vector<size_t> idleAtDestroy;
        VkResult presentResult = VK_SUCCESS;
        VkResult acquireWait = VK_SUCCESS;
        VkFence acquireFence{};
        std::vector<VkImageLayout> transitions;
        unsigned viewsDestroyed = 0;
        unsigned semaphoresDestroyed = 0;
        unsigned fencesDestroyed = 0;
        unsigned createdSemaphores = 0;
        unsigned presents = 0;
        unsigned createdFences = 0;
        bool capabilities = true;
        VkExtensionProperties surfaceMaintenance{VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME};
        VkExtensionProperties deviceMaintenance{VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME};
        bool maintenance = true;
        bool feature = true;
        VkResult idleResult = VK_SUCCESS;
        VkResult createResult = VK_SUCCESS;
        VkResult imageResult = VK_SUCCESS;
        size_t idleCount = 0;
        VkFence lastPresent = VK_NULL_HANDLE;
        std::vector<VkFence> enqueuedFences;
        std::vector<VkFence> successfulWaits;
        std::vector<size_t> waitsAtDestroy;
        bool failDiagnostic = false;
        VkFence pending = VK_NULL_HANDLE;
    };

    SurfaceState state;

    struct CompletedQueue final : detail::QueueProgress
    {
        uint64_t completed = 0;
        uint64_t LastSubmitted() const override { return completed; }
        uint64_t LastCompleted() const override { return completed; }
        std::optional<RhiError> Poll() override { return {}; }
        std::variant<CompletionStatus, RhiError> Wait(uint64_t, uint64_t) override
        {
            return CompletionStatus::Completed;
        }
        detail::SubmitState disposition = detail::SubmitState::ExecutionUnknown;
        bool lost = false;
        void ConfirmDeviceLoss() noexcept override { lost = true; }
        void ReleaseCompletedStorage() override {}
    };

    struct Window
    {
        vulkan::Instance instance;
        vulkan::Surface surface{instance};
        vulkan::Device device;
        CompletedQueue queue;

        explicit Window(bool fences)
        {
            state = {};
            if (fences)
            {
                device.presentFenceExtension = VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
            }
        }

        auto Create(PresentMode mode = PresentMode::Immediate)
        {
            return device.CreateSwapchain(surface, {kExtent, mode});
        }
    };

    void CheckDevicePresentation()
    {
        Window window(false);
        const vulkan::PhysicalAdapter gpu{};
        const auto probe = [&](bool compute)
        { return vulkan::ProbePresentation(gpu, window.surface, compute); };

        state.swapchain = false;
        const auto missing = Take<AdapterRejection>(probe(false));
        Require(missing.reasons == std::vector<std::string>{"VK_KHR_swapchain unavailable"},
                "accepted a device without swapchain support");
        state.swapchain = true;
        const auto rejected = Take<AdapterRejection>(probe(true));
        Require(rejected.reasons.size() == 1 &&
                    rejected.reasons.front().find("compute") != std::string::npos,
                "accepted a graphics-only presentation queue for a compute request");
        state.supportResult = VK_ERROR_SURFACE_LOST_KHR;
        const auto lost = Take<RhiError>(probe(false));
        Require(lost.operation == "vkGetPhysicalDeviceSurfaceSupportKHR" && lost.backendCode &&
                    lost.backendCode->value == state.supportResult,
                "a failed queue query was reported as missing support");

        state.supportResult = VK_SUCCESS;
        state.queueFlags |= VK_QUEUE_COMPUTE_BIT;
        for (bool fences : {false, true})
        {
            if (fences)
            {
                window.instance.extensions.push_back(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
            }
            auto setup = Take(probe(true));
            VkPhysicalDeviceVulkan13Features tail{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            void* features = &tail;
            std::vector<const char*> names{VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME};
            setup.Enable(names, features);
            Require(setup.queueFamilyIndex == 0 && names.size() == (fences ? 3u : 2u) &&
                        std::string_view(names[0]) ==
                            VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME &&
                        std::string_view(names[1]) == VK_KHR_SWAPCHAIN_EXTENSION_NAME,
                    "enabling presentation lost a device extension");
            if (fences)
            {
                const auto* maintenance =
                    static_cast<const VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT*>(features);
                Require(
                    std::string_view(names[2]) == VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME &&
                        features != &tail && maintenance &&
                        maintenance->sType ==
                            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT &&
                        maintenance->swapchainMaintenance1 && maintenance->pNext == &tail,
                    "present fences broke the device feature chain");
            }
            else
            {
                Require(!setup.presentFenceExtension && features == &tail,
                        "base presentation changed the device feature chain");
            }
        }
    }

    void CheckSerialCapabilities()
    {
        Window window(false);
        window.surface.replacement = vulkan::SwapchainReplacement::Serial;
        const auto check = [&](const char* expected)
        {
            const bool enabled = expected != nullptr;
            window.instance.extensions =
                Take(vulkan::GetPresentationInstanceExtensions("test_surface"));
            auto setup = Take(vulkan::ProbePresentation({}, window.surface, false));
            std::vector<const char*> names;
            void* features = nullptr;
            setup.Enable(names, features);
            AdapterInfo adapter;
            setup.AddDetails(adapter);
            const auto detail = std::ranges::find(adapter.backendDetails, "swapchainRetirement",
                                                  &BackendDetail::key);
            Require(detail != adapter.backendDetails.end() &&
                        (setup.presentFenceExtension != nullptr) == enabled &&
                        names.size() == (enabled ? 2u : 1u) && (features != nullptr) == enabled &&
                        (!enabled || (std::string_view(names.back()) == expected &&
                                      features == &setup.maintenance &&
                                      setup.maintenance.swapchainMaintenance1)) &&
                        detail->value ==
                            (enabled ? std::string(expected) + " present fences"
                                     : "base WSI (serial rebuild blocked after queued present)"),
                    "serial retirement differs from enabled presentation features");
        };
        check(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
        state.capabilities = false;
        check(nullptr);
        state.capabilities = true;
        state.maintenance = false;
        check(nullptr);
        state.maintenance = true;
        state.feature = false;
        check(nullptr);
        state.feature = true;
        check(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
#if defined(VK_KHR_swapchain_maintenance1) && defined(VK_KHR_surface_maintenance1)
        state.surfaceMaintenance = {VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME};
        check(nullptr);
        state.deviceMaintenance = {VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME};
        check(VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
        state.surfaceMaintenance = {VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME};
        check(nullptr);
#endif
    }

    void CheckSupport(bool fences, bool immediate)
    {
        Window window(fences);
        state.modes.push_back(immediate ? kImmediate : kMailbox);
        auto result = window.Create();
        if (fences && immediate)
        {
            auto chain = Take(std::move(result));
            Require(state.created == std::vector{kImmediate} &&
                        chain->GetInfo().presentMode == PresentMode::Immediate,
                    "IMMEDIATE was not selected and reported");
            return;
        }
        const auto error = Take<RhiError>(std::move(result));
        Require(state.created.empty() && error.kind == RhiErrorKind::Backend &&
                    !error.backendCode && error.operation == "create swapchain" &&
                    error.message == (fences ? "the surface does not support IMMEDIATE"
                                             : "IMMEDIATE needs present fences to release old "
                                               "generations, and this device has none"),
                "the missing IMMEDIATE prerequisite was not rejected before native creation");
        std::cout << "Controlled IMMEDIATE rejection (present fences: " << fences
                  << ", surface mode: " << immediate << ", native creates: " << state.created.size()
                  << "): " << FormatError(error) << '\n';
        auto fifo = Take(window.Create(PresentMode::Fifo));
        Require(state.created == std::vector{kFifo} &&
                    fifo->GetInfo().presentMode == PresentMode::Fifo,
                "IMMEDIATE prerequisites affected FIFO");
    }

    void CheckSurfaceChanges()
    {
        Window window(true);
        for (const auto result : {VK_ERROR_SURFACE_LOST_KHR, VK_ERROR_DEVICE_LOST})
        {
            state.queryResult = result;
            const auto failed = Take<RhiError>(window.Create());
            const auto kind =
                result == VK_ERROR_DEVICE_LOST ? RhiErrorKind::DeviceLost : RhiErrorKind::Backend;
            Require(failed.operation == "vkGetPhysicalDeviceSurfacePresentModesKHR" &&
                        failed.kind == kind && failed.backendCode &&
                        failed.backendCode->value == result && state.created.empty(),
                    "failed mode enumeration was classified as missing support");
        }
        state.queryResult = VK_SUCCESS;
        state.modes = {kFifo, kImmediate};
        auto chain = Take(window.Create());
        state.modes = {kFifo, kMailbox};
        Require(Take(chain->Rebuild({}, window.queue)) == RebuildStatus::Deferred,
                "zero client extent did not defer the rebuild");
        state.extent = {};
        Require(Take(chain->Rebuild(kExtent, window.queue)) == RebuildStatus::Deferred,
                "an undrawable surface did not defer the mode check");
        state.extent = {kExtent.width, kExtent.height};
        const auto lost = Take<RhiError>(chain->Rebuild(kExtent, window.queue));
        Require(lost.operation == "rebuild swapchain" && lost.kind == RhiErrorKind::Backend &&
                    !lost.backendCode &&
                    lost.message == "the surface no longer supports IMMEDIATE" &&
                    state.created == std::vector{kImmediate} && state.destroyed.empty() &&
                    chain->GetInfo().generation == 1,
                "loss of IMMEDIATE did not stop replacement before native creation");
    }

    struct ImageLifetime final : detail::SwapchainImageLifetime
    {
        unsigned retired = 0;
        unsigned released = 0;
        void RetireImages(uint64_t) override { ++retired; }
        void ReleaseImages(uint64_t) override { ++released; }
    };

    void CheckSerialRefusal(VkResult result, bool returning = false)
    {
        Window window(false);
        window.surface.replacement = vulkan::SwapchainReplacement::Serial;
        ImageLifetime lifetime;
        auto chain = Take(window.Create(PresentMode::Fifo));
        chain->SetImageLifetime(lifetime);
        const auto image = Take(chain->Acquire(0, window.queue));
        if (returning)
        {
            // Exercise the native cancellation recorder. Its present has exactly the same
            // retirement requirements as an output even if no color was counted.
            vulkan::GraphicsCommands commands(window.device);
            auto texture = chain->BorrowImage(image.index);
            const auto info = chain->GetInfo();
            const auto record = chain->GetReturnRecorder();
            Require(record != nullptr, "missing return recorder");
            record(commands, *texture, {info.extent.width, info.extent.height, info.format});
            Require(state.transitions == std::vector{VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                                     VK_IMAGE_LAYOUT_PRESENT_SRC_KHR},
                    "return did not prepare an image for presentation");
        }
        Require(Take(chain->PrepareSubmit(image.index)) != nullptr, "missing submit sync");
        chain->Submitted(image.index, ++window.queue.completed);
        state.presentResult = result;
        const auto presented = chain->Present(image.index, window.queue, window.queue.disposition);
        if (result == VK_ERROR_SURFACE_LOST_KHR)
        {
            Require(Take<detail::NativePresentError>(presented).returned,
                    "surface loss did not queue the wait");
        }
        else
        {
            const auto expected = result == VK_SUCCESS          ? PresentStatus::Presented
                                  : result == VK_SUBOPTIMAL_KHR ? PresentStatus::Suboptimal
                                                                : PresentStatus::OutOfDate;
            Require(Take(presented) == expected, "unexpected presentation disposition");
        }
        Require(state.presents == 1 && !state.lastPresent, "expected one unfenced present");
        const auto rebuilt = chain->Rebuild(kExtent, window.queue);
        const auto* error = std::get_if<RhiError>(&rebuilt);
        Require(error && error->operation == "rebuild swapchain" &&
                    error->kind == RhiErrorKind::Backend && !error->backendCode &&
                    error->message.find("present fence") != std::string::npos,
                "serial rebuild accepted an unproven presentation");
        Require(chain->GetInfo().generation == 1 && !state.idleCount &&
                    state.predecessors.size() == 1 && state.destroyed.empty() &&
                    !lifetime.retired && !lifetime.released && !state.viewsDestroyed &&
                    !state.semaphoresDestroyed && !state.fencesDestroyed,
                "refusal drained, replaced or released the old generation");
        state.idleResult = VK_ERROR_OUT_OF_HOST_MEMORY;
        auto shutdown = chain->DrainPresentation(window.queue);
        Require(shutdown && shutdown->message == "swapchain shutdown: device idle" &&
                    state.destroyed.empty(),
                "failed shutdown released the retained chain");
        state.idleResult = VK_SUCCESS;
        tests::Check(chain->DrainPresentation(window.queue));
        chain.reset();
        Require(state.destroyed == std::vector<uintptr_t>{1} && lifetime.released == 1 &&
                    state.viewsDestroyed == 1 && state.semaphoresDestroyed == 2 &&
                    state.fencesDestroyed == 1,
                "final shutdown did not release the retained resources once");
    }

    void CheckUnpresentedReplacement()
    {
        Window window(false);
        window.surface.replacement = vulkan::SwapchainReplacement::Serial;
        auto chain = Take(window.Create(PresentMode::Fifo));
        Require(Take(chain->Rebuild(kExtent, window.queue)) == RebuildStatus::Rebuilt &&
                    state.destroyedAtCreate == std::vector<size_t>{0, 1} &&
                    state.predecessors == std::vector<uintptr_t>{0, 0} &&
                    chain->GetInfo().generation == 2,
                "unused generation could not be replaced without present fences");
        tests::Check(chain->DrainPresentation(window.queue));
    }

    void CheckSerialReplacement()
    {
        Window window(true);
        window.surface.replacement = vulkan::SwapchainReplacement::Serial;
        auto chain = Take(window.Create(PresentMode::Fifo));
        const auto image = Take(chain->Acquire(0, window.queue));
        Require(Take(chain->PrepareSubmit(image.index)) != nullptr, "missing submit sync");
        chain->Submitted(image.index, ++window.queue.completed);
        Require(Take(chain->Present(image.index, window.queue, window.queue.disposition)) ==
                        PresentStatus::Presented &&
                    state.lastPresent,
                "missing present fence");
        Require(Take(chain->Rebuild({}, window.queue)) == RebuildStatus::Deferred &&
                    state.idleCount == 0 && state.destroyed.empty(),
                "a deferred rebuild drained a usable chain");

        state.acquireWait = VK_TIMEOUT;
        const auto timeout = Take<RhiError>(chain->Rebuild(kExtent, window.queue));
        Require(timeout.operation == "vkWaitForFences" &&
                    timeout.message == "swapchain rebuild: acquire fence" && state.idleCount == 0 &&
                    state.destroyed.empty(),
                "failed acquisition drain retired the predecessor or reported shutdown");
        state.acquireWait = VK_SUCCESS;
        state.idleResult = VK_ERROR_OUT_OF_HOST_MEMORY;
        auto idleFailure = chain->Rebuild(kExtent, window.queue);
        Require(std::holds_alternative<RhiError>(idleFailure),
                "serial rebuild skipped the required drain");
        auto failure = Take<RhiError>(std::move(idleFailure));
        Require(failure.operation == "vkDeviceWaitIdle" &&
                    failure.message == "swapchain rebuild: device idle" &&
                    state.created.size() == 1 && state.destroyed.empty(),
                "a failed drain must preserve the predecessor");
        state.idleResult = VK_SUCCESS;
        state.pending = state.lastPresent;
        failure = Take<RhiError>(chain->Rebuild(kExtent, window.queue));
        Require(failure.backendCode && failure.backendCode->value == VK_TIMEOUT &&
                    failure.message == "swapchain rebuild: present fences" &&
                    state.created.size() == 1 && state.destroyed.empty(),
                "serial replacement ignored the pending present fence");
        state.pending = VK_NULL_HANDLE;

        state.createResult = VK_ERROR_INITIALIZATION_FAILED;
        failure = Take<RhiError>(chain->Rebuild(kExtent, window.queue));
        Require(failure.operation == "vkCreateSwapchainKHR" &&
                    state.destroyed == std::vector<uintptr_t>{1} &&
                    Take<AcquireStatus>(chain->Acquire(0, window.queue)) ==
                        AcquireStatus::OutOfDate,
                "failed replacement left a retired image available");
        state.createResult = VK_SUCCESS;
        state.imageResult = VK_ERROR_OUT_OF_HOST_MEMORY;
        failure = Take<RhiError>(chain->Rebuild(kExtent, window.queue));
        Require(failure.operation == "vkGetSwapchainImagesKHR" &&
                    state.destroyed == std::vector<uintptr_t>{1, 2} &&
                    Take<AcquireStatus>(chain->Acquire(0, window.queue)) ==
                        AcquireStatus::OutOfDate,
                "partial replacement was retained or exposed");
        state.imageResult = VK_SUCCESS;

        for (uint64_t expected = 2; expected <= 3; ++expected)
        {
            Require(Take(chain->Rebuild(kExtent, window.queue)) == RebuildStatus::Rebuilt &&
                        chain->GetInfo().generation == expected,
                    "retry did not publish exactly one new generation");
        }
        Require(state.predecessors == std::vector<uintptr_t>{0, 0, 0, 0, 0} &&
                    state.destroyedAtCreate == std::vector<size_t>{0, 1, 1, 2, 3} &&
                    state.idleAtDestroy == std::vector<size_t>{3, 3, 4},
                "serial replacement overlapped native generations or drained an empty slot");
        tests::Check(chain->DrainPresentation(window.queue));
        chain.reset();
        Require(state.destroyed == std::vector<uintptr_t>{1, 2, 3, 4},
                "serial shutdown released a generation twice or missed one");
    }

    void CheckQueuedReplacements()
    {
        Window window(true);
        window.surface.replacement = vulkan::SwapchainReplacement::Serial;
        auto chain = Take(window.Create(PresentMode::Fifo));
        std::vector<VkFence> queued;
        for (unsigned generation = 1; generation <= 3; ++generation)
        {
            const auto image = Take(chain->Acquire(0, window.queue));
            Require(chain->GetInfo().generation == generation &&
                        Take(chain->PrepareSubmit(image.index)) != nullptr,
                    "missing generation");
            chain->Submitted(image.index, ++window.queue.completed);
            Require(Take(chain->Present(image.index, window.queue, window.queue.disposition)) ==
                            PresentStatus::Presented &&
                        state.presents == generation && state.lastPresent &&
                        std::ranges::find(queued, state.lastPresent) == queued.end(),
                    "missing distinct queued present fence");
            queued.push_back(state.lastPresent);
            if (generation < 3)
            {
                state.pending = state.lastPresent;
                Require(std::holds_alternative<RhiError>(chain->Rebuild(kExtent, window.queue)) &&
                            state.created.size() == generation &&
                            state.destroyed.size() == generation - 1,
                        "retired before the current generation's fence signaled");
                state.pending = VK_NULL_HANDLE;
                Require(Take(chain->Rebuild(kExtent, window.queue)) == RebuildStatus::Rebuilt,
                        "queued replacement did not recover");
            }
            else
            {
                tests::Check(chain->DrainPresentation(window.queue));
                chain.reset();
            }
            Require(state.successfulWaits == queued && state.destroyed.size() == generation &&
                        state.destroyed.back() == generation &&
                        state.waitsAtDestroy.back() == generation,
                    "present fence wait did not precede destruction");
        }
        Require(state.predecessors == std::vector<uintptr_t>{0, 0, 0} &&
                    state.destroyedAtCreate == std::vector<size_t>{0, 1, 2},
                "created a successor before releasing its queued predecessor");
    }

#if ORIGO_PLATFORM(WINDOWS)
    void CheckWaitLoss()
    {
        Window window(false);
        auto kind = RhiErrorKind::Backend;
        bool threw = false;
        try
        {
            static_cast<void>(window.device.graphics.Wait(1, 0, "swapchain shutdown", kind));
        }
        catch (const std::bad_alloc&)
        {
            threw = true;
        }
        const bool pending = test::AllocationCounter::ClearPendingFailure();
        Require(threw && !pending && kind == RhiErrorKind::DeviceLost,
                "timeline lost the native result while formatting a wait error");
    }

    void CheckPresentDisposition(VkResult result, detail::SubmitState expected)
    {
        Window window(true);
        auto chain = Take(window.Create(PresentMode::Fifo));
        const auto image = Take(chain->Acquire(0, window.queue));
        Require(Take(chain->PrepareSubmit(image.index)) != nullptr, "missing submit sync");
        chain->Submitted(image.index, ++window.queue.completed);
        state.presentResult = result;
        state.failDiagnostic = true;
        bool threw = false;
        try
        {
            static_cast<void>(chain->Present(image.index, window.queue, window.queue.disposition));
        }
        catch (const std::bad_alloc&)
        {
            threw = true;
        }
        const bool pending = test::AllocationCounter::ClearPendingFailure();
        Require(threw && !pending && window.queue.disposition == expected && state.presents == 1,
                "presentation diagnosis changed the native queue effect");
        state.failDiagnostic = false;
        if (expected == detail::SubmitState::NotEnqueued)
        {
            Require(state.enqueuedFences.empty(), "a rejection left a pending fence");
            state.presentResult = VK_SUCCESS;
            Require(Take(chain->Present(image.index, window.queue, window.queue.disposition)) ==
                            PresentStatus::Presented &&
                        state.presents == 2,
                    "could not present the original submission again");
        }
        Require(state.enqueuedFences.size() == 1, "expected one queued presentation");
        tests::Check(chain->DrainPresentation(window.queue));
    }

    void CheckDiagnosticFailure(bool present, bool lost)
    {
        Window window(true);
        auto chain = Take(window.Create(PresentMode::Fifo));
        const auto image = Take(chain->Acquire(0, window.queue));
        Require(Take(chain->PrepareSubmit(image.index)) != nullptr, "missing submit sync");
        chain->Submitted(image.index, ++window.queue.completed);
        if (!present)
        {
            Require(Take(chain->Present(image.index, window.queue, window.queue.disposition)) ==
                        PresentStatus::Presented,
                    "missing presentation before the drain fault");
        }
        state.failDiagnostic = true;
        state.idleResult = lost ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
        state.presentResult = lost ? VK_ERROR_DEVICE_LOST : VK_ERROR_UNKNOWN;
        bool threw = false;
        try
        {
            if (present)
            {
                static_cast<void>(
                    chain->Present(image.index, window.queue, window.queue.disposition));
            }
            else
            {
                static_cast<void>(chain->DrainPresentation(window.queue));
            }
        }
        catch (const std::bad_alloc&)
        {
            threw = true;
        }
        const bool pending = test::AllocationCounter::ClearPendingFailure();
        const bool confirmed = present ? window.queue.disposition == detail::SubmitState::DeviceLost
                                       : window.queue.lost;
        Require(threw && !pending && confirmed == lost,
                "diagnostic changed the native loss classification");
        // The shared window tests verify the decision to retain. Here exercise its
        // native effect on a real Vulkan generation, including both sets of sync objects.
        if (!confirmed)
        {
            window.device.RetainNativeUntilExit();
        }
        chain.reset();
        Require(state.presents == 1 && state.createdFences >= 2 && state.createdSemaphores >= 2 &&
                    state.destroyed.size() == (lost ? 1u : 0u) &&
                    state.viewsDestroyed == (lost ? 1u : 0u) &&
                    state.fencesDestroyed == (lost ? state.createdFences : 0u) &&
                    state.semaphoresDestroyed == (lost ? state.createdSemaphores : 0u),
                "native teardown lost its retention or device-loss disposition");
    }
#endif

    void CheckRetirement()
    {
        Window window(true);
        state.modes = {kFifo, kImmediate};
        auto chain = Take(window.Create());
        for (uint64_t generation = 1; generation <= 3; ++generation)
        {
            const auto info = chain->GetInfo();
            Require(info.generation == generation && info.presentMode == PresentMode::Immediate &&
                        Take(chain->Present(0, window.queue, window.queue.disposition)) ==
                            PresentStatus::Presented,
                    "unexpected IMMEDIATE generation or presentation");
            if (generation == 1)
            {
                state.pending = state.lastPresent;
            }
            if (generation < 3)
            {
                Require(Take(chain->Rebuild(kExtent, window.queue)) == RebuildStatus::Rebuilt,
                        "failed to replace an IMMEDIATE generation");
            }
        }
        Require(state.predecessors == std::vector<uintptr_t>{0, 1, 2} && state.idleCount == 0,
                "overlapping replacement stopped forwarding the current swapchain");
        Require(state.created == std::vector{kImmediate, kImmediate, kImmediate} &&
                    state.destroyed == std::vector<uintptr_t>{2},
                "the second generation did not retire independently of the first");
        const auto timeout = chain->DrainPresentation(window.queue);
        Require(timeout && timeout->backendCode && timeout->backendCode->value == VK_TIMEOUT,
                "device idle was mistaken for completion of the pending present");
        state.pending = VK_NULL_HANDLE;
        tests::Check(chain->DrainPresentation(window.queue));
        chain.reset();
        std::ranges::sort(state.destroyed);
        Require(state.destroyed == std::vector<uintptr_t>{1, 2, 3},
                "shutdown did not release the remaining generations");
    }
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(
    const char*, uint32_t* count, VkExtensionProperties* properties)
{
    *count = state.capabilities ? 4 : 3;
    if (properties)
    {
        properties[0] = {VK_KHR_SURFACE_EXTENSION_NAME};
        properties[1] = {"test_surface"};
        properties[2] = state.surfaceMaintenance;
        if (state.capabilities)
        {
            properties[3] = {VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME};
        }
    }
    return VK_SUCCESS;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(
    VkPhysicalDevice, const char*, uint32_t* count, VkExtensionProperties* properties)
{
    *count = state.swapchain ? (state.maintenance ? 2 : 1) : 0;
    if (properties && state.swapchain)
    {
        properties[0] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        if (state.maintenance)
        {
            properties[1] = state.deviceMaintenance;
        }
    }
    return VK_SUCCESS;
}

extern "C" VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(
    VkPhysicalDevice, uint32_t* count, VkQueueFamilyProperties* properties)
{
    *count = 1;
    if (properties)
    {
        properties->queueCount = 1;
        properties->queueFlags = state.queueFlags;
    }
}

extern "C" VKAPI_ATTR void VKAPI_CALL
vkGetPhysicalDeviceFeatures2(VkPhysicalDevice, VkPhysicalDeviceFeatures2* features)
{
    auto* maintenance =
        static_cast<VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT*>(features->pNext);
    Require(maintenance &&
                maintenance->sType ==
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT,
            "unexpected feature query");
    maintenance->swapchainMaintenance1 = state.feature ? VK_TRUE : VK_FALSE;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice,
                                                                               uint32_t,
                                                                               VkSurfaceKHR,
                                                                               VkBool32* supported)
{
    *supported = VK_TRUE;
    return state.supportResult;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
    VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR* caps)
{
    caps->currentExtent = state.extent;
    caps->maxImageExtent = state.extent;
    caps->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    caps->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    return VK_SUCCESS;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfaceFormatsKHR(
    VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkSurfaceFormatKHR* formats)
{
    *count = 1;
    if (formats)
    {
        *formats = {VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    }
    return VK_SUCCESS;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceSurfacePresentModesKHR(
    VkPhysicalDevice, VkSurfaceKHR, uint32_t* count, VkPresentModeKHR* modes)
{
    *count = static_cast<uint32_t>(state.modes.size());
    if (modes)
    {
        std::ranges::copy(state.modes, modes);
    }
    return state.queryResult;
}

// One image per generation. Use distinct opaque handles to track the native waits and releases.
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateSwapchainKHR(VkDevice,
                                                               const VkSwapchainCreateInfoKHR* info,
                                                               const VkAllocationCallbacks*,
                                                               VkSwapchainKHR* chain)
{
    state.predecessors.push_back(reinterpret_cast<uintptr_t>(info->oldSwapchain));
    state.destroyedAtCreate.push_back(state.destroyed.size());
    if (state.createResult != VK_SUCCESS)
    {
        return state.createResult;
    }
    state.created.push_back(info->presentMode);
    *chain = reinterpret_cast<VkSwapchainKHR>(state.created.size());
    return VK_SUCCESS;
}

extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroySwapchainKHR(VkDevice, VkSwapchainKHR chain,
                                                            const VkAllocationCallbacks*)
{
    if (chain)
    {
        state.destroyed.push_back(reinterpret_cast<uintptr_t>(chain));
        state.idleAtDestroy.push_back(state.idleCount);
        state.waitsAtDestroy.push_back(state.successfulWaits.size());
    }
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkGetSwapchainImagesKHR(VkDevice, VkSwapchainKHR,
                                                                  uint32_t* count, VkImage* images)
{
    if (state.imageResult != VK_SUCCESS)
    {
        return state.imageResult;
    }
    *count = 1;
    if (images)
    {
        *images = VK_NULL_HANDLE;
    }
    return VK_SUCCESS;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice, const VkImageViewCreateInfo*,
                                                            const VkAllocationCallbacks*,
                                                            VkImageView* view)
{
    *view = reinterpret_cast<VkImageView>(state.created.size());
    return VK_SUCCESS;
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice, VkImageView view,
                                                         const VkAllocationCallbacks*)
{
    if (view)
    {
        ++state.viewsDestroyed;
    }
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateSemaphore(VkDevice, const VkSemaphoreCreateInfo*,
                                                            const VkAllocationCallbacks*,
                                                            VkSemaphore* semaphore)
{
    *semaphore = reinterpret_cast<VkSemaphore>(static_cast<uintptr_t>(++state.createdSemaphores));
    return VK_SUCCESS;
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(VkDevice, VkSemaphore semaphore,
                                                         const VkAllocationCallbacks*)
{
    if (semaphore)
    {
        ++state.semaphoresDestroyed;
    }
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(VkDevice, const VkFenceCreateInfo*,
                                                        const VkAllocationCallbacks*,
                                                        VkFence* fence)
{
    *fence = reinterpret_cast<VkFence>(static_cast<uintptr_t>(++state.createdFences));
    return VK_SUCCESS;
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice, VkFence fence,
                                                     const VkAllocationCallbacks*)
{
    if (fence)
    {
        ++state.fencesDestroyed;
    }
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue, const VkPresentInfoKHR* info)
{
    const auto* fences = static_cast<const VkSwapchainPresentFenceInfoEXT*>(info->pNext);
    Require(info->waitSemaphoreCount == 1 && info->pWaitSemaphores[0], "missing presentation wait");
    ++state.presents;
    state.lastPresent = fences ? fences->pFences[0] : VK_NULL_HANDLE;
    if (state.lastPresent &&
        (state.presentResult == VK_SUCCESS || state.presentResult == VK_SUBOPTIMAL_KHR ||
         state.presentResult == VK_ERROR_OUT_OF_DATE_KHR ||
         state.presentResult == VK_ERROR_SURFACE_LOST_KHR))
    {
        state.enqueuedFences.push_back(state.lastPresent);
    }
#if ORIGO_PLATFORM(WINDOWS)
    if (state.failDiagnostic)
    {
        origo::rhi::test::AllocationCounter::FailNextAllocation();
    }
#endif
    return state.presentResult;
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkAcquireNextImageKHR(VkDevice, VkSwapchainKHR, uint64_t,
                                                                VkSemaphore, VkFence fence,
                                                                uint32_t* index)
{
    state.acquireFence = fence;
    *index = 0;
    return VK_SUCCESS;
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkGetFenceStatus(VkDevice, VkFence)
{
    return VK_NOT_READY;
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier2(VkCommandBuffer,
                                                            const VkDependencyInfo* info)
{
    state.transitions.push_back(info->pImageMemoryBarriers[0].newLayout);
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkCmdBeginRendering(VkCommandBuffer, const VkRenderingInfo*)
{
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkCmdEndRendering(VkCommandBuffer)
{
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(VkDevice, uint32_t, const VkFence* fences,
                                                          VkBool32, uint64_t)
{
    if (*fences == state.acquireFence)
    {
        return state.acquireWait;
    }
    if (*fences == state.pending)
    {
        return VK_TIMEOUT;
    }
    if (std::ranges::find(state.enqueuedFences, *fences) != state.enqueuedFences.end())
    {
        state.successfulWaits.push_back(*fences);
    }
    return VK_SUCCESS;
}
#if ORIGO_PLATFORM(WINDOWS)
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkWaitSemaphores(VkDevice, const VkSemaphoreWaitInfo*,
                                                           uint64_t)
{
    origo::rhi::test::AllocationCounter::FailNextAllocation();
    return VK_ERROR_DEVICE_LOST;
}
#endif

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice)
{
    ++state.idleCount;
#if ORIGO_PLATFORM(WINDOWS)
    if (state.failDiagnostic)
    {
        origo::rhi::test::AllocationCounter::FailNextAllocation();
    }
#endif
    return state.idleResult;
}

int main()
{
    try
    {
        for (bool fences : {false, true})
        {
            for (bool immediate : {false, true})
            {
                CheckSupport(fences, immediate);
            }
        }
        CheckDevicePresentation();
        CheckSerialCapabilities();
        CheckSurfaceChanges();
        CheckRetirement();
        for (const auto result :
             {VK_SUCCESS, VK_SUBOPTIMAL_KHR, VK_ERROR_OUT_OF_DATE_KHR, VK_ERROR_SURFACE_LOST_KHR})
        {
            CheckSerialRefusal(result);
        }
        CheckSerialRefusal(VK_SUCCESS, true);
        CheckUnpresentedReplacement();
        CheckSerialReplacement();
        CheckQueuedReplacements();
#if ORIGO_PLATFORM(WINDOWS)
        CheckWaitLoss();
        CheckPresentDisposition(VK_ERROR_OUT_OF_HOST_MEMORY, detail::SubmitState::NotEnqueued);
        CheckPresentDisposition(VK_ERROR_OUT_OF_DEVICE_MEMORY, detail::SubmitState::NotEnqueued);
        CheckPresentDisposition(VK_ERROR_SURFACE_LOST_KHR, detail::SubmitState::Enqueued);
        for (const bool lost : {false, true})
        {
            CheckDiagnosticFailure(true, lost);
            CheckDiagnosticFailure(false, lost);
        }
#endif
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
