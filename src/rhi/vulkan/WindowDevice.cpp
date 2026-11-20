#include <origo/rhi/WindowDevice.h>

#include "Swapchain.h"
#include "VulkanGraphics.h"

#include <origo/core/DevAssert.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <vulkan/vulkan_win32.h>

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
        constexpr uint64_t kFaultTestTimelineValue = 2;
        constexpr std::array<float, 4> kCleanupColor{0.0f, 0.0f, 0.0f, 1.0f};
        std::atomic<uint64_t> nextAcquisitionId{1};

        struct SurfaceFormat
        {
            VkFormat format;
            std::string_view name;
        };

        constexpr SurfaceFormat kSurfaceFormats[] = {{VK_FORMAT_B8G8R8A8_SRGB, "BGRA8_SRGB"},
                                                     {VK_FORMAT_R8G8B8A8_SRGB, "RGBA8_SRGB"},
                                                     {VK_FORMAT_B8G8R8A8_UNORM, "BGRA8_UNORM"},
                                                     {VK_FORMAT_R8G8B8A8_UNORM, "RGBA8_UNORM"}};

        struct SurfaceSetup
        {
            uint32_t queueFamilyIndex;
            vulkan::SwapchainSupport swapchain;
            const char* presentFenceExtension = nullptr;
        };

        template <class Value, class Query>
        std::variant<std::vector<Value>, RhiError>
        QueryWindowList(Query query, const char* operation, const std::string& context)
        {
            constexpr int kMaxAttempts = 4;
            for (int attempt = 0; attempt < kMaxAttempts; ++attempt)
            {
                uint32_t count = 0;
                VkResult result = query(&count, nullptr);
                if (result != VK_SUCCESS)
                {
                    return RhiError{operation, context, result};
                }
                std::vector<Value> values(count);
                if (count == 0)
                {
                    return values;
                }
                result = query(&count, values.data());
                if (result == VK_SUCCESS)
                {
                    values.resize(count);
                    return values;
                }
                if (result != VK_INCOMPLETE)
                {
                    return RhiError{operation, context, result};
                }
            }
            return RhiError{operation, context + ": list kept changing", VK_INCOMPLETE};
        }

        bool HasExtension(std::span<const VkExtensionProperties> extensions, std::string_view name)
        {
            return std::ranges::any_of(extensions, [name](const auto& extension)
                                       { return extension.extensionName == name; });
        }

        std::variant<std::vector<const char*>, RhiError> GetWindowInstanceExtensions()
        {
            auto queried = QueryWindowList<VkExtensionProperties>(
                [](uint32_t* count, VkExtensionProperties* entries)
                { return vkEnumerateInstanceExtensionProperties(nullptr, count, entries); },
                "vkEnumerateInstanceExtensionProperties", "window presentation");
            if (auto* error = std::get_if<RhiError>(&queried))
            {
                return std::move(*error);
            }
            const auto& available = std::get<std::vector<VkExtensionProperties>>(queried);
            std::vector<const char*> names{VK_KHR_SURFACE_EXTENSION_NAME,
                                           VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
            if (HasExtension(available, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME))
            {
                if (HasExtension(available, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME))
                {
                    names.push_back(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
                }
#if defined(VK_KHR_swapchain_maintenance1) && defined(VK_KHR_surface_maintenance1)
                if (HasExtension(available, VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME))
                {
                    names.push_back(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
                }
#endif
                if (names.size() > 2)
                {
                    names.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
                }
            }
            return names;
        }

        const char*
        GetPresentFenceExtension(VkPhysicalDevice gpu,
                                 std::span<const VkExtensionProperties> deviceExtensions,
                                 std::span<const char* const> instanceExtensions)
        {
            const auto hasInstance = [&](std::string_view name)
            {
                return std::ranges::any_of(instanceExtensions, [name](const char* extension)
                                           { return extension == name; });
            };
            const char* extension = nullptr;
            if (hasInstance(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME) &&
                HasExtension(deviceExtensions, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
            {
                extension = VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
            }
#if defined(VK_KHR_swapchain_maintenance1) && defined(VK_KHR_surface_maintenance1)
            if (hasInstance(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME) &&
                HasExtension(deviceExtensions, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
            {
                extension = VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
            }
#endif
            if (extension)
            {
                VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
                VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
                features.pNext = &maintenance;
                vkGetPhysicalDeviceFeatures2(gpu, &features);
                if (maintenance.swapchainMaintenance1)
                {
                    return extension;
                }
            }
            return nullptr;
        }

        std::variant<vulkan::SwapchainSupport, RhiError>
        ProbeSwapchain(VkPhysicalDevice gpu, VkSurfaceKHR surface, const std::string& name)
        {
            VkSurfaceCapabilitiesKHR caps{};
            const VkResult result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps);
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkGetPhysicalDeviceSurfaceCapabilitiesKHR", name, result};
            }
            if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
            {
                return RhiError{"swapchain support",
                                "swapchain images cannot be used as color attachments",
                                {}};
            }
            auto formats = QueryWindowList<VkSurfaceFormatKHR>(
                [&](uint32_t* count, VkSurfaceFormatKHR* entries)
                { return vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, count, entries); },
                "vkGetPhysicalDeviceSurfaceFormatsKHR", name);
            if (auto* error = std::get_if<RhiError>(&formats))
            {
                return std::move(*error);
            }
            for (const auto& preferred : kSurfaceFormats)
            {
                if (std::ranges::any_of(std::get<std::vector<VkSurfaceFormatKHR>>(formats),
                                        [&](const VkSurfaceFormatKHR& candidate)
                                        {
                                            return candidate.format == preferred.format &&
                                                   candidate.colorSpace ==
                                                       VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
                                        }))
                {
                    return vulkan::SwapchainSupport{caps, preferred.format, preferred.name};
                }
            }
            return RhiError{"swapchain support",
                            "no RGBA8 or BGRA8 surface format in the sRGB nonlinear color space",
                            {}};
        }

        std::variant<SurfaceSetup, std::monostate, RhiError>
        ProbeSurface(const vulkan::PhysicalAdapter& gpu, VkSurfaceKHR surface,
                     std::span<const char* const> instanceExtensions,
                     std::vector<std::string>& reasons)
        {
            const auto& name = gpu.info.name;
            const auto extensions = QueryWindowList<VkExtensionProperties>(
                [&](uint32_t* count, VkExtensionProperties* entries)
                {
                    return vkEnumerateDeviceExtensionProperties(gpu.handle, nullptr, count,
                                                                entries);
                },
                "vkEnumerateDeviceExtensionProperties", name);
            if (const auto* error = std::get_if<RhiError>(&extensions))
            {
                return *error;
            }
            const auto& available = std::get<std::vector<VkExtensionProperties>>(extensions);
            if (!HasExtension(available, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
            {
                reasons.emplace_back("VK_KHR_swapchain unavailable");
                return std::monostate{};
            }

            uint32_t count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(gpu.handle, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            vkGetPhysicalDeviceQueueFamilyProperties(gpu.handle, &count, families.data());
            std::optional<uint32_t> graphicsPresentFamily;
            for (uint32_t index = 0; index < count; ++index)
            {
                if (!families[index].queueCount ||
                    !(families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                {
                    continue;
                }
                VkBool32 present = VK_FALSE;
                const VkResult result =
                    vkGetPhysicalDeviceSurfaceSupportKHR(gpu.handle, index, surface, &present);
                if (result != VK_SUCCESS)
                {
                    return RhiError{"vkGetPhysicalDeviceSurfaceSupportKHR", name, result};
                }
                if (present)
                {
                    graphicsPresentFamily = index;
                    break;
                }
            }
            if (!graphicsPresentFamily)
            {
                reasons.emplace_back(
                    "no queue family supports both graphics and presentation to this window");
                return std::monostate{};
            }

            auto swapchain = ProbeSwapchain(gpu.handle, surface, name);
            if (auto* error = std::get_if<RhiError>(&swapchain))
            {
                if (error->backendCode)
                {
                    return std::move(*error);
                }
                reasons.push_back(std::move(error->message));
                return std::monostate{};
            }
            return SurfaceSetup{
                *graphicsPresentFamily, std::get<vulkan::SwapchainSupport>(swapchain),
                GetPresentFenceExtension(gpu.handle, available, instanceExtensions)};
        }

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

        VkResult InjectResult(const char* operation, const char* context, uint64_t value,
                              unsigned attempt, VkResult result)
        {
            const auto message =
                std::format("[simulation] {}: {} at timeline {}, attempt {}; skipped Vulkan call "
                            "(VkResult {})\n",
                            operation, context, value, attempt, static_cast<int>(result));
            std::fputs(message.c_str(), stderr);
            return result;
        }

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
        vulkan::Instance instance;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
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
        WindowFaultTest faultTest = WindowFaultTest::None;
        bool failed = false;
        bool queueExecutionUnknown = false;
        bool drainedForShutdown = false;
#if ORIGO_DEVELOPMENT_BUILD
        std::thread::id ownerThread = std::this_thread::get_id();
#endif

        std::optional<RhiError> DrainForShutdown(WindowFaultTest test)
        {
            if (queueExecutionUnknown)
            {
                return RhiError{"window shutdown", "queue execution unknown", {}};
            }
            if (submitted > completed)
            {
                const auto result = test == WindowFaultTest::ShutdownWaitTimeout
                                        ? InjectResult("vkWaitSemaphores", "window shutdown",
                                                       submitted, 1, VK_TIMEOUT)
                                        : vulkan::WaitForGraphics(device, timeline, submitted);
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
                const auto result = test == WindowFaultTest::ShutdownDeviceLost
                                        ? InjectResult("vkDeviceWaitIdle", "window shutdown",
                                                       submitted, 1, VK_ERROR_DEVICE_LOST)
                                        : vkDeviceWaitIdle(device);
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
                const auto error =
                    drainedForShutdown ? std::nullopt : DrainForShutdown(WindowFaultTest::None);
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
                    instance.release();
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
            if (surface)
            {
                vkDestroySurfaceKHR(instance.get(), surface, nullptr);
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
            const auto wait = [&](unsigned attempt, uint64_t timeoutNs)
            {
                if (value == kFaultTestTimelineValue &&
                    (faultTest == WindowFaultTest::WaitExhausted ||
                     (faultTest == WindowFaultTest::WaitTimeout && attempt == 1)))
                {
                    return InjectResult("vkWaitSemaphores", "window graphics wait", value, attempt,
                                        VK_TIMEOUT);
                }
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
            auto probed = ProbeSwapchain(gpu, surface, adapter.name);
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

        VkResult SubmitWindowGraphics(VkCommandBuffer commands, WindowBatchKind batch,
                                      vulkan::PresentSync sync, uint64_t value, unsigned attempt)
        {
            if (value == kFaultTestTimelineValue)
            {
                if (batch == WindowBatchKind::Clear && attempt == 1)
                {
                    if (faultTest == WindowFaultTest::SubmitNotEnqueued)
                    {
                        return InjectResult("vkQueueSubmit2", "window clear", value, attempt,
                                            VK_ERROR_OUT_OF_HOST_MEMORY);
                    }
                    if (faultTest == WindowFaultTest::DeviceLost)
                    {
                        return InjectResult("vkQueueSubmit2", "window clear", value, attempt,
                                            VK_ERROR_DEVICE_LOST);
                    }
                }
                if (batch == WindowBatchKind::Cleanup &&
                    (faultTest == WindowFaultTest::CleanupExhausted ||
                     (faultTest == WindowFaultTest::CleanupNotEnqueued && attempt == 1)))
                {
                    return InjectResult("vkQueueSubmit2", "window cleanup", value, attempt,
                                        VK_ERROR_OUT_OF_HOST_MEMORY);
                }
            }
            return vulkan::SubmitGraphics(queue, commands, timeline, value, sync);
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
            const auto queued =
                TryEnqueue("vkQueueSubmit2", frameKind, next, [&](unsigned attempt)
                           { return SubmitWindowGraphics(commands, batch, sync, next, attempt); });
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
                TryEnqueue("vkQueuePresentKHR", frameKind, next,
                           [&](unsigned attempt)
                           {
                               if (faultTest == WindowFaultTest::PresentNotEnqueued &&
                                   next == kFaultTestTimelineValue && attempt == 1)
                               {
                                   return InjectResult("vkQueuePresentKHR", frameKind, next,
                                                       attempt, VK_ERROR_OUT_OF_HOST_MEMORY);
                               }
                               return swapchain->Present(queue, index);
                           });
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
        if (auto error = state->DrainForShutdown(state->faultTest))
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

    WindowDeviceResult WindowDevice::Create(Win32WindowHandle window, WindowExtent clientExtent,
                                            std::optional<AdapterUuid> requested,
                                            WindowFaultTest faultTest)
    {
        auto extensions = GetWindowInstanceExtensions();
        if (auto* error = std::get_if<RhiError>(&extensions))
        {
            return {{}, std::move(*error)};
        }
        const auto& instanceExtensions = std::get<std::vector<const char*>>(extensions);
        auto enumerated = vulkan::EnumeratePhysicalAdapters(instanceExtensions);
        if (auto* error = std::get_if<RhiError>(&enumerated))
        {
            return {{}, std::move(*error)};
        }
        auto& inventory = std::get<vulkan::AdapterInventory>(enumerated);
        auto state = std::make_unique<State>();
        state->faultTest = faultTest;
        state->instance = std::move(inventory.instance);
        VkWin32SurfaceCreateInfoKHR surface{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        surface.hwnd = static_cast<HWND>(window.hwnd);
        surface.hinstance = static_cast<HINSTANCE>(window.hinstance);
        VkSurfaceKHR createdSurface = VK_NULL_HANDLE;
        const auto created =
            vkCreateWin32SurfaceKHR(state->instance.get(), &surface, nullptr, &createdSurface);
        if (created != VK_SUCCESS)
        {
            return {{}, RhiError{"vkCreateWin32SurfaceKHR", "sandbox window", created}};
        }
        state->surface = createdSurface;

        vulkan::SortGraphicsCandidates(inventory.adapters);
        std::vector<AdapterCandidate> candidates;
        bool foundRequested = false;
        const vulkan::PhysicalAdapter* selected = nullptr;
        SurfaceSetup selectedSetup{};
        for (const auto& gpu : inventory.adapters)
        {
            const bool matches = !requested || gpu.info.deviceUuid == *requested;
            foundRequested |= matches;
            auto& candidate = candidates.emplace_back(AdapterCandidate{gpu.info, {}});
            vulkan::CheckGraphicsCapabilities(gpu, candidate.rejectionReasons);
            if (!candidate.rejectionReasons.empty())
            {
                continue;
            }
            const auto probed =
                ProbeSurface(gpu, state->surface, instanceExtensions, candidate.rejectionReasons);
            if (const auto* error = std::get_if<RhiError>(&probed))
            {
                return {std::move(candidates), *error};
            }
            if (const auto* setup = std::get_if<SurfaceSetup>(&probed))
            {
                candidate.adapter.graphicsQueueFamilyIndex = setup->queueFamilyIndex;
                if (!selected && matches)
                {
                    selected = &gpu;
                    selectedSetup = *setup;
                }
            }
        }
        if (!selected)
        {
            std::string reason = "no adapter meets the window device requirements";
            if (requested)
            {
                reason = foundRequested
                             ? "requested adapter does not meet the window device requirements"
                             : "requested adapter UUID not found";
            }
            return {std::move(candidates), RhiError{"adapter selection", std::move(reason), {}}};
        }
        state->presentFenceExtension = selectedSetup.presentFenceExtension;
        const char* deviceExtensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME,
                                          state->presentFenceExtension};
        VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
        maintenance.swapchainMaintenance1 = VK_TRUE;
        auto logical = vulkan::CreateGraphicsDevice(
            *selected, selectedSetup.queueFamilyIndex,
            std::span(deviceExtensions, state->presentFenceExtension ? 2u : 1u),
            state->presentFenceExtension ? &maintenance : nullptr);
        if (auto* error = std::get_if<RhiError>(&logical))
        {
            return {std::move(candidates), std::move(*error)};
        }
        state->gpu = selected->handle;
        state->device = std::get<VkDevice>(logical);
        vkGetDeviceQueue(state->device, selectedSetup.queueFamilyIndex, 0, &state->queue);
        if (!state->queue)
        {
            return {std::move(candidates),
                    RhiError{"vkGetDeviceQueue", "no window graphics queue returned", {}}};
        }
        state->adapter = selected->info;
        state->adapter.graphicsQueueFamilyIndex = selectedSetup.queueFamilyIndex;
        auto swapchain =
            vulkan::Swapchain::Create(state->device, state->surface, selectedSetup.swapchain,
                                      {clientExtent.width, clientExtent.height}, nullptr,
                                      state->presentFenceExtension != nullptr);
        if (auto* error = std::get_if<RhiError>(&swapchain))
        {
            return {std::move(candidates), std::move(*error)};
        }
        state->swapchain = std::get<std::unique_ptr<vulkan::Swapchain>>(std::move(swapchain));
        if (auto error = state->CreateFrameSlots(selectedSetup.queueFamilyIndex))
        {
            return {std::move(candidates), std::move(*error)};
        }
        return {std::move(candidates), WindowDevice(std::move(state))};
    }
}
