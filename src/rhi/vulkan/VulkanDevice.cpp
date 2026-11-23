#include "VulkanDevice.h"

#include "VulkanSurfaceSupport.h"
#include "VulkanInstance.h"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        VkResult QueryColorTarget(VkPhysicalDevice gpu, VkImageFormatProperties& properties)
        {
            return vkGetPhysicalDeviceImageFormatProperties(
                gpu, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                vulkan::kColorTargetUsage, 0, &properties);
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

    }

    std::optional<uint32_t> vulkan::FindMemoryType(const VkPhysicalDeviceMemoryProperties& memory,
                                                   uint32_t allowedTypes,
                                                   VkMemoryPropertyFlags required)
    {
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        {
            if ((allowedTypes & (1u << i)) &&
                (memory.memoryTypes[i].propertyFlags & required) == required)
            {
                return i;
            }
        }
        return {};
    }

    std::optional<RhiError> vulkan::CheckColorReadback(const PhysicalAdapter& gpu,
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
            !(image.sampleCounts & VK_SAMPLE_COUNT_1_BIT) || image.maxExtent.width < desc.width ||
            image.maxExtent.height < desc.height)
        {
            reasons.emplace_back(
                std::to_string(desc.width) + "x" + std::to_string(desc.height) +
                " single-sample RGBA8_UNORM color attachment / transfer source unavailable");
        }
        VkPhysicalDeviceMemoryProperties memory{};
        vkGetPhysicalDeviceMemoryProperties(gpu.handle, &memory);
        if (!FindMemoryType(memory, UINT32_MAX, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
        {
            reasons.emplace_back("no host-visible memory type");
        }
        return {};
    }

    RhiError vulkan::Error(const char* operation, const char* message, VkResult result,
                           bool executionUnknown)
    {
        if (result == VK_ERROR_DEVICE_LOST)
        {
            return {operation, message, vulkan::Code(result), RhiErrorKind::DeviceLost};
        }
        return {operation, message, vulkan::Code(result),
                executionUnknown ? RhiErrorKind::ExecutionUnknown : RhiErrorKind::Backend};
    }

    vulkan::Device::~Device()
    {
        if (device && retainNative)
        {
            std::fputs("Retained Vulkan device until process exit\n", stderr);
        }
        else if (device)
        {
            vkDestroySemaphore(device, graphics.timeline, nullptr);
            vkDestroyDevice(device, nullptr);
        }
    }

    uint32_t vulkan::Device::MaxCopyRowPitch() const
    {
        return static_cast<uint32_t>(std::numeric_limits<int32_t>::max());
    }

    void vulkan::Device::DisableSimulation()
    {
#if ORIGO_DEVELOPMENT_BUILD
        faults.Disable();
#endif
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
        auto created = vulkan::CreateGraphicsDevice(gpu, queue.familyIndex,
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
        const auto result = vulkan::CreateGraphicsTimeline(native, &queue.timeline);
        if (result != VK_SUCCESS)
        {
            queue.timeline = VK_NULL_HANDLE;
            return vulkan::Error("vkCreateSemaphore", "graphics timeline", result);
        }
        return detail::CreatedDevice{std::move(state), std::move(adapter)};
    }
}
