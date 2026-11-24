#include "VulkanInstance.h"

#include "VulkanDevice.h"
#include "VulkanResources.h"
#include "VulkanResults.h"
#include "VulkanSurfaceSupport.h"

#include <origo/core/Platform.h>

#include <algorithm>
#include <cstdio>
#include <span>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        // The base requirements of every device: Vulkan 1.4, a graphics queue family, timeline
        // semaphores, synchronization2 and dynamic rendering. Device creation enables these features.
        void CheckGraphicsCapabilities(const vulkan::PhysicalAdapter& gpu,
                                       std::vector<std::string>& reasons)
        {
            if (!gpu.graphicsQueueFamilyIndex)
            {
                reasons.emplace_back("no graphics queue family");
            }
            if (gpu.apiVersion < VK_API_VERSION_1_4)
            {
                reasons.emplace_back("Vulkan 1.4 required");
                return;
            }

            VkPhysicalDeviceVulkan12Features features12{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            VkPhysicalDeviceVulkan13Features features13{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            features.pNext = &features12;
            features12.pNext = &features13;
            vkGetPhysicalDeviceFeatures2(gpu.handle, &features);
            if (!features12.timelineSemaphore)
            {
                reasons.emplace_back("timelineSemaphore unavailable");
            }
            if (!features13.synchronization2)
            {
                reasons.emplace_back("synchronization2 unavailable");
            }
            if (!features13.dynamicRendering)
            {
                reasons.emplace_back("dynamicRendering unavailable");
            }
        }

        VkResult QueryColorTarget(VkPhysicalDevice gpu, VkImageFormatProperties& properties)
        {
            return vkGetPhysicalDeviceImageFormatProperties(
                gpu, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                vulkan::kColorTargetUsage, 0, &properties);
        }

        [[nodiscard]] std::optional<RhiError> CheckColorReadback(const vulkan::PhysicalAdapter& gpu,
                                                                 const TextureDesc& desc,
                                                                 std::vector<std::string>& reasons)
        {
            VkImageFormatProperties image{};
            const VkResult result = QueryColorTarget(gpu.handle, image);
            if (result != VK_SUCCESS && result != VK_ERROR_FORMAT_NOT_SUPPORTED)
            {
                return RhiError{"vkGetPhysicalDeviceImageFormatProperties", gpu.info.name,
                                vulkan::Code(result)};
            }
            if (result == VK_ERROR_FORMAT_NOT_SUPPORTED ||
                !(image.sampleCounts & VK_SAMPLE_COUNT_1_BIT) ||
                image.maxExtent.width < desc.width || image.maxExtent.height < desc.height)
            {
                reasons.emplace_back(
                    std::to_string(desc.width) + "x" + std::to_string(desc.height) +
                    " single-sample RGBA8_UNORM color attachment / transfer source unavailable");
            }
            VkPhysicalDeviceMemoryProperties memory{};
            vkGetPhysicalDeviceMemoryProperties(gpu.handle, &memory);
            if (!vulkan::FindMemoryType(memory, UINT32_MAX, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            {
                reasons.emplace_back("no host-visible memory type");
            }
            return {};
        }

        // Replaces the queue family and retirement details from enumeration with what the
        // device actually uses.
        void SetPresentationDetails(AdapterInfo& adapter, uint32_t queueFamilyIndex,
                                    const char* presentFenceExtension)
        {
            std::erase_if(adapter.backendDetails,
                          [](const BackendDetail& detail)
                          {
                              return detail.key == "graphicsQueueFamily" ||
                                     detail.key == "graphicsPresentQueueFamily" ||
                                     detail.key == "swapchainRetirement";
                          });
            vulkan::AddQueueFamilyDetail(adapter, queueFamilyIndex, true);
            vulkan::AddSwapchainRetirementDetail(adapter, presentFenceExtension);
        }

        // Enables the features that CheckGraphicsCapabilities requires.
        std::variant<VkDevice, RhiError>
        CreateGraphicsDevice(const vulkan::PhysicalAdapter& gpu, uint32_t queueFamilyIndex,
                             std::span<const char* const> extensions, void* additionalFeatures)
        {
            const float priority = 1.0f;
            VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            queue.queueFamilyIndex = queueFamilyIndex;
            queue.queueCount = 1;
            queue.pQueuePriorities = &priority;

            VkPhysicalDeviceVulkan13Features enabled13{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            enabled13.synchronization2 = VK_TRUE;
            enabled13.dynamicRendering = VK_TRUE;
            enabled13.pNext = additionalFeatures;
            VkPhysicalDeviceVulkan12Features enabled12{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            enabled12.timelineSemaphore = VK_TRUE;
            enabled12.pNext = &enabled13;
            VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            info.pNext = &enabled12;
            info.queueCreateInfoCount = 1;
            info.pQueueCreateInfos = &queue;
            info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
            info.ppEnabledExtensionNames = extensions.data();
            VkDevice device = VK_NULL_HANDLE;
            const VkResult result = vkCreateDevice(gpu.handle, &info, nullptr, &device);
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkCreateDevice", gpu.info.name, vulkan::Code(result)};
            }
            return device;
        }
    }

    vulkan::Instance::~Instance()
    {
        if (retainUntilExit)
        {
            instance.release();
            std::fputs("Retained Vulkan instance until process exit\n", stderr);
        }
    }

#if !ORIGO_PLATFORM(WINDOWS)
    std::variant<std::unique_ptr<detail::SurfaceBackend>, RhiError>
    vulkan::Instance::CreateSurface(Win32WindowHandle)
    {
        return RhiError{"surface creation", "presentation is not supported on this platform", {}};
    }
#endif

    std::variant<std::unique_ptr<detail::InstanceBackend>, RhiError>
    detail::CreateVulkanInstance(const InstanceDesc& desc)
    {
        uint32_t version = VK_API_VERSION_1_0;
        auto enumerateVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
            vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
        if (enumerateVersion)
        {
            const VkResult result = enumerateVersion(&version);
            if (result != VK_SUCCESS)
            {
                return RhiError{"vkEnumerateInstanceVersion", "Loader query failed",
                                vulkan::Code(result)};
            }
        }
        auto state = std::make_unique<vulkan::Instance>();
        state->details.push_back(
            {"loaderVersion", "Vulkan loader", vulkan::FormatVersion(version)});
        if (version < VK_API_VERSION_1_4)
        {
            return RhiError{"loader version",
                            "Vulkan 1.4 required, found " + vulkan::FormatVersion(version),
                            std::nullopt};
        }
        if (desc.presentation)
        {
#if ORIGO_PLATFORM(WINDOWS)
            auto extensions =
                vulkan::GetPresentationInstanceExtensions(vulkan::GetPlatformSurfaceExtension());
            if (auto* error = std::get_if<RhiError>(&extensions))
            {
                return std::move(*error);
            }
            state->extensions = std::get<std::vector<const char*>>(std::move(extensions));
#else
            return RhiError{
                "instance creation", "presentation is not supported on this platform", {}};
#endif
        }

        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "Origo";
        app.apiVersion = VK_API_VERSION_1_4;
        VkInstanceCreateInfo createInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        createInfo.pApplicationInfo = &app;
        createInfo.enabledExtensionCount = static_cast<uint32_t>(state->extensions.size());
        createInfo.ppEnabledExtensionNames = state->extensions.data();
        VkInstance instance = VK_NULL_HANDLE;
        const VkResult result = vkCreateInstance(&createInfo, nullptr, &instance);
        if (result != VK_SUCCESS)
        {
            return RhiError{"vkCreateInstance",
                            desc.presentation ? "Presentation instance creation failed"
                                              : "Headless instance creation failed",
                            vulkan::Code(result)};
        }
        state->instance.reset(instance);
        return state;
    }

    std::variant<std::vector<AdapterCandidate>, RhiError>
    vulkan::Instance::Enumerate(const detail::SurfaceBackend* target,
                                const std::optional<TextureDesc>& colorReadback)
    {
        const auto surface =
            target ? static_cast<const vulkan::Surface*>(target)->surface : VK_NULL_HANDLE;
        auto enumerated = vulkan::EnumeratePhysicalAdapters(instance.get());
        if (auto* error = std::get_if<RhiError>(&enumerated))
        {
            return std::move(*error);
        }

        auto& fresh = std::get<std::vector<vulkan::PhysicalAdapter>>(enumerated);
        std::vector<AdapterCandidate> candidates;
        candidates.reserve(fresh.size());
        for (uint32_t index = 0; index < fresh.size(); ++index)
        {
            auto& gpu = fresh[index];
            std::vector<std::string> reasons;
            CheckGraphicsCapabilities(gpu, reasons);
            if (reasons.empty() && colorReadback)
            {
                if (auto error = CheckColorReadback(gpu, *colorReadback, reasons))
                {
                    return std::move(*error);
                }
            }
            std::optional<uint32_t> presentFamily;
            const char* presentFenceExtension = nullptr;
            if (reasons.empty() && surface)
            {
                const auto probed = vulkan::ProbePresentation(gpu, surface, extensions, reasons);
                if (const auto* error = std::get_if<RhiError>(&probed))
                {
                    return *error;
                }
                if (const auto* setup = std::get_if<vulkan::PresentationSetup>(&probed))
                {
                    presentFamily = setup->queueFamilyIndex;
                    presentFenceExtension = setup->presentFenceExtension;
                }
            }
            vulkan::AddQueueFamilyDetail(
                gpu.info, presentFamily ? presentFamily : gpu.graphicsQueueFamilyIndex,
                presentFamily.has_value());
            if (presentFamily)
            {
                vulkan::AddSwapchainRetirementDetail(gpu.info, presentFenceExtension);
            }
            candidates.push_back({{}, gpu.info, std::move(reasons)});
        }
        adapters = std::move(fresh);
        return candidates;
    }

    std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
    vulkan::Instance::CreateDevice(uint32_t index, const detail::SurfaceBackend* surface,
                                   const std::optional<TextureDesc>& colorReadback)
    {
        const auto& gpu = adapters[index];
        std::optional<vulkan::PresentationSetup> presentation;
        if (surface)
        {
            const auto& target = static_cast<const vulkan::Surface&>(*surface);
            // Enumeration keeps no presentation setup. Probe again for the queue family,
            // swapchain support and present fences, which may have changed with the window.
            AdapterRejection rejection;
            auto probed =
                vulkan::ProbePresentation(gpu, target.surface, this->extensions, rejection.reasons);
            if (auto* error = std::get_if<RhiError>(&probed))
            {
                return std::move(*error);
            }
            if (!std::holds_alternative<vulkan::PresentationSetup>(probed))
            {
                return rejection;
            }
            presentation = std::get<vulkan::PresentationSetup>(probed);
        }
        else if (!gpu.graphicsQueueFamilyIndex)
        {
            return RhiError{"create device", gpu.info.name + ": no graphics queue family", {}};
        }

        auto state = std::make_unique<vulkan::Device>();
        auto& queue = state->graphics;
        queue.familyIndex =
            presentation ? presentation->queueFamilyIndex : *gpu.graphicsQueueFamilyIndex;
        const char* presentFenceExtension =
            presentation ? presentation->presentFenceExtension : nullptr;
        const char* deviceExtensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, presentFenceExtension};
        const size_t extensionCount = presentation ? (presentFenceExtension ? 2 : 1) : 0;
        VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
        maintenance.swapchainMaintenance1 = VK_TRUE;
        auto created = CreateGraphicsDevice(gpu, queue.familyIndex,
                                            std::span(deviceExtensions, extensionCount),
                                            presentFenceExtension ? &maintenance : nullptr);
        if (auto* error = std::get_if<RhiError>(&created))
        {
            return std::move(*error);
        }
        state->gpu = gpu.handle;
        state->device = std::get<VkDevice>(created);
        auto adapter = gpu.info;
        state->adapterName = adapter.name;
        state->presentFenceExtension = presentFenceExtension;
        if (presentation)
        {
            SetPresentationDetails(adapter, queue.familyIndex, presentFenceExtension);
        }
        vkGetPhysicalDeviceMemoryProperties(gpu.handle, &state->memory);
        VkPhysicalDeviceVulkan13Properties vulkan13{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties.pNext = &vulkan13;
        vkGetPhysicalDeviceProperties2(gpu.handle, &properties);
        state->maxBufferSize = vulkan13.maxBufferSize;
        VkImageFormatProperties image{};
        const auto colorResult = QueryColorTarget(gpu.handle, image);
        if (colorResult != VK_SUCCESS && colorResult != VK_ERROR_FORMAT_NOT_SUPPORTED)
        {
            return vulkan::Error("vkGetPhysicalDeviceImageFormatProperties", "color target",
                                 colorResult);
        }
        if (colorResult == VK_SUCCESS && (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT))
        {
            state->maxColorExtent = {image.maxExtent.width, image.maxExtent.height};
        }
        if (colorReadback)
        {
            auto footprint = detail::DescribeCopyFootprint(*state, *colorReadback, 1);
            if (auto* error = std::get_if<RhiError>(&footprint))
            {
                return AdapterRejection{{error->message}};
            }
            const auto size = std::get<CopyFootprint>(footprint).sizeBytes;
            if (size > state->maxBufferSize)
            {
                return AdapterRejection{{"requested readback exceeds the maximum buffer size"}};
            }
            VkBufferCreateInfo bufferInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bufferInfo.size = size;
            bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            VkBuffer probe = VK_NULL_HANDLE;
            const auto native = state->device;
            const auto result = vkCreateBuffer(native, &bufferInfo, nullptr, &probe);
            if (result != VK_SUCCESS)
            {
                return vulkan::Error("vkCreateBuffer", "readback buffer probe", result);
            }
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(native, probe, &requirements);
            vkDestroyBuffer(native, probe, nullptr);
            if (!vulkan::FindMemoryType(state->memory, requirements.memoryTypeBits,
                                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            {
                return AdapterRejection{
                    {"transfer destination buffer has no compatible host-visible memory type"}};
            }
        }

        const auto native = state->device;
        vkGetDeviceQueue(native, queue.familyIndex, 0, &queue.queue);
        if (!queue.queue)
        {
            return RhiError{"vkGetDeviceQueue", gpu.info.name + ": no graphics queue returned", {}};
        }
        VkSemaphoreTypeCreateInfo timelineType{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        timelineType.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo timelineInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        timelineInfo.pNext = &timelineType;
        const auto result = vkCreateSemaphore(native, &timelineInfo, nullptr, &queue.timeline);
        if (result != VK_SUCCESS)
        {
            queue.timeline = VK_NULL_HANDLE;
            return vulkan::Error("vkCreateSemaphore", "graphics timeline", result);
        }
        return detail::CreatedDevice{std::move(state), std::move(adapter)};
    }
}
