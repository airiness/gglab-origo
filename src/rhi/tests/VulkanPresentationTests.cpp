#include "VulkanDevice.h"
#include "VulkanInstance.h"
#include "VulkanPresentation.h"

#include <origo/core/Require.h>
#include <origo/rhi/test/ResultTestSupport.h>

#include <algorithm>
#include <cstdint>
#include <iostream>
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
        VkFence lastPresent = VK_NULL_HANDLE;
        VkFence pending = VK_NULL_HANDLE;
    };

    SurfaceState state;

    struct CompletedQueue final : detail::QueueProgress
    {
        uint64_t LastSubmitted() const override { return 0; }
        uint64_t LastCompleted() const override { return 0; }
        std::optional<RhiError> Poll() override { return {}; }
        std::variant<CompletionStatus, RhiError> Wait(uint64_t, uint64_t) override
        {
            return CompletionStatus::Completed;
        }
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

    void CheckRetirement()
    {
        Window window(true);
        state.modes = {kFifo, kImmediate};
        auto chain = Take(window.Create());
        for (uint64_t generation = 1; generation <= 3; ++generation)
        {
            const auto info = chain->GetInfo();
            Require(info.generation == generation && info.presentMode == PresentMode::Immediate &&
                        Take(chain->Present(0, window.queue)) == PresentStatus::Presented,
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

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(
    VkPhysicalDevice, const char*, uint32_t* count, VkExtensionProperties* properties)
{
    *count = state.swapchain ? 2 : 0;
    if (properties && state.swapchain)
    {
        properties[0] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        properties[1] = {VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME};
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
    maintenance->swapchainMaintenance1 = VK_TRUE;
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

// This fixture presents one image per generation. Use the generation number as the opaque
// swapchain and fence handles; attachment and semaphore operations do not need backing storage.
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateSwapchainKHR(VkDevice,
                                                               const VkSwapchainCreateInfoKHR* info,
                                                               const VkAllocationCallbacks*,
                                                               VkSwapchainKHR* chain)
{
    state.created.push_back(info->presentMode);
    *chain = reinterpret_cast<VkSwapchainKHR>(state.created.size());
    return VK_SUCCESS;
}

extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroySwapchainKHR(VkDevice, VkSwapchainKHR chain,
                                                            const VkAllocationCallbacks*)
{
    state.destroyed.push_back(reinterpret_cast<uintptr_t>(chain));
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkGetSwapchainImagesKHR(VkDevice, VkSwapchainKHR,
                                                                  uint32_t* count, VkImage* images)
{
    *count = 1;
    if (images)
    {
        *images = VK_NULL_HANDLE;
    }
    return VK_SUCCESS;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice, const VkImageViewCreateInfo*,
                                                            const VkAllocationCallbacks*,
                                                            VkImageView*)
{
    return VK_SUCCESS;
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice, VkImageView,
                                                         const VkAllocationCallbacks*)
{
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateSemaphore(VkDevice, const VkSemaphoreCreateInfo*,
                                                            const VkAllocationCallbacks*,
                                                            VkSemaphore*)
{
    return VK_SUCCESS;
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(VkDevice, VkSemaphore,
                                                         const VkAllocationCallbacks*)
{
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(VkDevice, const VkFenceCreateInfo*,
                                                        const VkAllocationCallbacks*,
                                                        VkFence* fence)
{
    *fence = reinterpret_cast<VkFence>(state.created.size());
    return VK_SUCCESS;
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice, VkFence,
                                                     const VkAllocationCallbacks*)
{
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue, const VkPresentInfoKHR* info)
{
    const auto* fences = static_cast<const VkSwapchainPresentFenceInfoEXT*>(info->pNext);
    if (!fences || !fences->pFences[0])
    {
        return VK_ERROR_UNKNOWN;
    }
    state.lastPresent = fences->pFences[0];
    return VK_SUCCESS;
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkWaitForFences(VkDevice, uint32_t, const VkFence* fences,
                                                          VkBool32, uint64_t)
{
    return *fences == state.pending ? VK_TIMEOUT : VK_SUCCESS;
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice)
{
    return VK_SUCCESS;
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
        CheckSurfaceChanges();
        CheckRetirement();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
