#include <origo/rhi/WindowDevice.h>

#include "Swapchain.h"
#include "VulkanGraphics.h"

#include <origo/core/DevAssert.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <vulkan/vulkan_win32.h>

#include <algorithm>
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
        constexpr const char* kInstanceExtensions[] = {VK_KHR_SURFACE_EXTENSION_NAME,
                                                       VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
        constexpr const char* kDeviceExtensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        constexpr size_t kFrameSlotCount = 2;
        constexpr auto kColorOutput = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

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

        std::variant<SurfaceSetup, std::monostate, RhiError>
        ProbeSurface(const vulkan::PhysicalAdapter& gpu, VkSurfaceKHR surface,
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
            if (std::ranges::none_of(
                    std::get<std::vector<VkExtensionProperties>>(extensions), [](const auto& entry)
                    { return std::string_view(entry.extensionName) == kDeviceExtensions[0]; }))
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

            VkSurfaceCapabilitiesKHR caps{};
            const VkResult result =
                vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu.handle, surface, &caps);
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkGetPhysicalDeviceSurfaceCapabilitiesKHR", name, result};
            }
            if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
            {
                reasons.emplace_back("swapchain images cannot be used as color attachments");
                return std::monostate{};
            }
            const auto formats = QueryWindowList<VkSurfaceFormatKHR>(
                [&](uint32_t* formatCount, VkSurfaceFormatKHR* entries)
                {
                    return vkGetPhysicalDeviceSurfaceFormatsKHR(gpu.handle, surface, formatCount,
                                                                entries);
                },
                "vkGetPhysicalDeviceSurfaceFormatsKHR", name);
            if (const auto* error = std::get_if<RhiError>(&formats))
            {
                return *error;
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
                    return SurfaceSetup{*graphicsPresentFamily,
                                        {caps, preferred.format, preferred.name}};
                }
            }
            reasons.emplace_back(
                "no RGBA8 or BGRA8 surface format in the sRGB nonlinear color space");
            return std::monostate{};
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
            VkCommandBuffer commands = VK_NULL_HANDLE;
            VkSemaphore acquired = VK_NULL_HANDLE;
            VkFence acquireFence = VK_NULL_HANDLE;
            uint64_t completion = 0;
        };
    }

    struct WindowDevice::State
    {
        vulkan::Instance instance;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkQueue queue = VK_NULL_HANDLE;
        std::unique_ptr<vulkan::Swapchain> swapchain;
        VkSemaphore timeline = VK_NULL_HANDLE;
        AdapterInfo adapter;
        std::array<FrameSlot, kFrameSlotCount> slots;
        uint64_t submitted = 0;
        VkFence unsubmittedAcquire = VK_NULL_HANDLE;
        bool failed = false;
#if ORIGO_DEVELOPMENT_BUILD
        std::thread::id ownerThread = std::this_thread::get_id();
#endif

        ~State()
        {
            ORIGO_DEV_ASSERT(ownerThread == std::this_thread::get_id());
            if (device)
            {
                // An acquire that never reached a graphics submit is not covered by a timeline point.
                VkResult drained = VK_SUCCESS;
                if (unsubmittedAcquire)
                {
                    drained = vkWaitForFences(device, 1, &unsubmittedAcquire, VK_TRUE,
                                              vulkan::kGraphicsWaitTimeoutNs);
                }
                if (drained == VK_SUCCESS && (submitted || unsubmittedAcquire))
                {
                    // Base WSI does not give us a fence for the last presentation.
                    drained = vkDeviceWaitIdle(device);
                }
                if (drained != VK_SUCCESS && drained != VK_ERROR_DEVICE_LOST)
                {
                    std::fprintf(stderr, "window teardown: completion unconfirmed (VkResult %d)\n",
                                 static_cast<int>(drained));
                    // Retain unconfirmed Vulkan objects until process exit.
                    swapchain.release();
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
                swapchain.reset();
                vkDestroyDevice(device, nullptr);
            }
            if (surface)
            {
                vkDestroySurfaceKHR(instance.get(), surface, nullptr);
            }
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
                commands.commandBufferCount = 1;
                const VkResult result = vkAllocateCommandBuffers(device, &commands, &slot.commands);
                if (result != VK_SUCCESS)
                {
                    return RhiError{"vkAllocateCommandBuffers", "window frame slot", result};
                }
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

        std::variant<WindowFrame, RhiError> ClearAndPresent(const std::array<float, 4>& color)
        {
            auto& slot = slots[submitted % slots.size()];
            if (slot.completion)
            {
                const VkResult result = vulkan::WaitForGraphics(device, timeline, slot.completion);
                if (result != VK_SUCCESS)
                {
                    return RhiError{"vkWaitSemaphores",
                                    std::format("window graphics timeline {}", slot.completion),
                                    result};
                }
                if (const auto reset = vkResetFences(device, 1, &slot.acquireFence);
                    reset != VK_SUCCESS)
                {
                    return RhiError{"vkResetFences", "window frame acquire", reset};
                }
            }
            if (const auto reset = vkResetCommandPool(device, slot.pool, 0); reset != VK_SUCCESS)
            {
                return RhiError{"vkResetCommandPool", "window frame slot", reset};
            }
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (const auto result = vkBeginCommandBuffer(slot.commands, &begin);
                result != VK_SUCCESS)
            {
                return RhiError{"vkBeginCommandBuffer", "window clear", result};
            }

            uint32_t index = 0;
            const auto acquired = swapchain->Acquire(vulkan::kGraphicsWaitTimeoutNs, slot.acquired,
                                                     slot.acquireFence, index);
            if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR)
            {
                return RhiError{"vkAcquireNextImageKHR", "window swapchain", acquired};
            }
            unsubmittedAcquire = slot.acquireFence;
            const auto& image = swapchain->GetImage(index);
            // Full-attachment clear discards old contents. Chain the layout transition after the
            // acquire semaphore wait at COLOR_ATTACHMENT_OUTPUT, even when discarding.
            vulkan::TransitionColorImage(slot.commands, image.image, VK_IMAGE_LAYOUT_UNDEFINED,
                                         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, kColorOutput,
                                         VK_ACCESS_2_NONE, kColorOutput,
                                         VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            vulkan::RecordAttachmentClear(slot.commands, image.view, swapchain->GetExtent(), color);
            vulkan::TransitionColorImage(
                slot.commands, image.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, kColorOutput,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE);
            if (const auto result = vkEndCommandBuffer(slot.commands); result != VK_SUCCESS)
            {
                return RhiError{"vkEndCommandBuffer", "window clear", result};
            }
            const uint64_t next = submitted + 1;
            const auto queued =
                vulkan::SubmitGraphics(queue, slot.commands, timeline, next,
                                       vulkan::PresentSync{slot.acquired, image.readyToPresent});
            if (queued != VK_SUCCESS)
            {
                return RhiError{"vkQueueSubmit2", std::format("window image {}", index), queued};
            }
            submitted = next;
            slot.completion = next;
            unsubmittedAcquire = VK_NULL_HANDLE;

            const auto presented = swapchain->Present(queue, index);
            if (presented != VK_SUCCESS && presented != VK_SUBOPTIMAL_KHR)
            {
                return RhiError{"vkQueuePresentKHR",
                                std::format("window image {} (submitted timeline {})", index, next),
                                presented};
            }
            return WindowFrame{index, next,
                               acquired == VK_SUBOPTIMAL_KHR || presented == VK_SUBOPTIMAL_KHR};
        }
    };

    WindowDevice::WindowDevice(std::unique_ptr<State> state) : m_State(std::move(state))
    {
    }
    WindowDevice::WindowDevice(WindowDevice&&) noexcept = default;
    WindowDevice::~WindowDevice() = default;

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
        return {
            {extent.width, extent.height}, swapchain.GetImageCount(), swapchain.GetFormatName()};
    }

    std::variant<WindowFrame, RhiError>
    WindowDevice::ClearAndPresent(const std::array<float, 4>& color)
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        if (m_State->failed)
        {
            return RhiError{"clear and present", "the window presentation path has stopped", {}};
        }
        auto frame = m_State->ClearAndPresent(color);
        m_State->failed = std::holds_alternative<RhiError>(frame);
        return frame;
    }

    WindowDeviceResult WindowDevice::Create(Win32WindowHandle window, WindowExtent clientExtent,
                                            std::optional<AdapterUuid> requested)
    {
        auto enumerated = vulkan::EnumeratePhysicalAdapters(kInstanceExtensions);
        if (auto* error = std::get_if<RhiError>(&enumerated))
        {
            return {{}, std::move(*error)};
        }
        auto& inventory = std::get<vulkan::AdapterInventory>(enumerated);
        auto state = std::make_unique<State>();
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
            const auto probed = ProbeSurface(gpu, state->surface, candidate.rejectionReasons);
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
            std::string reason = "no adapter meets the Step 0 window requirements";
            if (requested)
            {
                reason = foundRequested
                             ? "requested adapter does not meet the Step 0 window requirements"
                             : "requested adapter UUID not found";
            }
            return {std::move(candidates), RhiError{"adapter selection", std::move(reason), {}}};
        }
        auto logical = vulkan::CreateGraphicsDevice(*selected, selectedSetup.queueFamilyIndex,
                                                    kDeviceExtensions);
        if (auto* error = std::get_if<RhiError>(&logical))
        {
            return {std::move(candidates), std::move(*error)};
        }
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
                                      {clientExtent.width, clientExtent.height});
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
