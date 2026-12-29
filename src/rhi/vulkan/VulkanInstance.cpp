#include "VulkanInstance.h"

#include "VulkanBindless.h"
#include "VulkanDevice.h"
#include "VulkanResources.h"
#include "VulkanResults.h"
#if ORIGO_RHI_HAS_PRESENTATION
#include "VulkanSurfaceSupport.h"
#endif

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

        // Replaces the queue family and retirement details from enumeration with what the
        // device actually uses.
        void SetQueueDetails(AdapterInfo& adapter, uint32_t queueFamilyIndex, bool presents = false,
                             [[maybe_unused]] const char* presentFenceExtension = nullptr)
        {
            std::erase_if(adapter.backendDetails,
                          [](const BackendDetail& detail)
                          {
                              return detail.key == "graphicsQueueFamily" ||
                                     detail.key == "graphicsPresentQueueFamily" ||
                                     detail.key == "swapchainRetirement";
                          });
            vulkan::AddQueueFamilyDetail(adapter, queueFamilyIndex, presents);
#if ORIGO_RHI_HAS_PRESENTATION
            if (presents)
            {
                vulkan::AddSwapchainRetirementDetail(adapter, presentFenceExtension);
            }
#endif
        }

        // Enables the features that CheckGraphicsCapabilities requires.
        std::variant<VkDevice, RhiError>
        CreateGraphicsDevice(const vulkan::PhysicalAdapter& gpu, uint32_t queueFamilyIndex,
                             std::span<const char* const> extensions, void* additionalFeatures,
                             bool bindless, bool& shaderDrawParameters)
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
            VkPhysicalDeviceFeatures core{};
            vulkan::BindlessFeatures shader;
            VkPhysicalDeviceVulkan11Features enabled11{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
            if (bindless)
            {
                VkPhysicalDeviceVulkan11Features supported{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
                VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                                &supported};
                vkGetPhysicalDeviceFeatures2(gpu.handle, &query);
                enabled11.shaderDrawParameters = supported.shaderDrawParameters;
                shaderDrawParameters = enabled11.shaderDrawParameters == VK_TRUE;
                enabled11.pNext = &enabled12;
                shader.Enable(core, enabled12, enabled13);
            }
            VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            info.pNext = bindless ? static_cast<void*>(&enabled11) : static_cast<void*>(&enabled12);
            info.queueCreateInfoCount = 1;
            info.pQueueCreateInfos = &queue;
            info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
            info.ppEnabledExtensionNames = extensions.data();
            info.pEnabledFeatures = bindless ? &core : nullptr;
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
#if ORIGO_RHI_HAS_PRESENTATION
        if (desc.presentation)
        {
            auto extensions =
                vulkan::GetPresentationInstanceExtensions(vulkan::GetPlatformSurfaceExtension());
            if (auto* error = std::get_if<RhiError>(&extensions))
            {
                return std::move(*error);
            }
            state->extensions = std::get<std::vector<const char*>>(std::move(extensions));
        }
#endif

        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "Origo";
        app.apiVersion = VK_API_VERSION_1_4;
        VkInstanceCreateInfo createInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        createInfo.pApplicationInfo = &app;
#if ORIGO_RHI_HAS_PRESENTATION
        createInfo.enabledExtensionCount = static_cast<uint32_t>(state->extensions.size());
        createInfo.ppEnabledExtensionNames = state->extensions.data();
#endif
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
    vulkan::Instance::Enumerate(const detail::SurfaceBackend* target)
    {
        return EnumerateAdapters(target, nullptr);
    }

    std::variant<std::vector<AdapterCandidate>, RhiError>
    vulkan::Instance::EnumerateBindless(const detail::SurfaceBackend* target,
                                        const BindlessDesc& request)
    {
        return EnumerateAdapters(target, &request);
    }

    std::variant<std::vector<AdapterCandidate>, RhiError>
    vulkan::Instance::EnumerateAdapters([[maybe_unused]] const detail::SurfaceBackend* target,
                                        const BindlessDesc* request)
    {
#if ORIGO_RHI_HAS_PRESENTATION
        const auto surface =
            target ? static_cast<const vulkan::Surface*>(target)->surface : VK_NULL_HANDLE;
#endif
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
            std::optional<MeshShaderLimits> meshLimits;
            auto graphicsFamily = gpu.graphicsQueueFamilyIndex;
            if (request && gpu.apiVersion >= VK_API_VERSION_1_4)
            {
                auto support = QueryBindless(gpu.handle, *request, reasons);
                if (auto* error = std::get_if<RhiError>(&support))
                {
                    return std::move(*error);
                }
                meshLimits = std::get<BindlessInfo>(support).meshShader;
                graphicsFamily = FindGraphicsComputeQueue(gpu.handle);
                if (!graphicsFamily)
                {
                    reasons.emplace_back("no graphics and compute queue family");
                }
            }
            bool presents = false;
#if ORIGO_RHI_HAS_PRESENTATION
            const char* presentFenceExtension = nullptr;
            if (reasons.empty() && surface)
            {
                const auto probed = vulkan::ProbePresentation(gpu, surface, extensions, reasons,
                                                              request != nullptr);
                if (const auto* error = std::get_if<RhiError>(&probed))
                {
                    return *error;
                }
                if (const auto* setup = std::get_if<vulkan::PresentationSetup>(&probed))
                {
                    graphicsFamily = setup->queueFamilyIndex;
                    presents = true;
                    presentFenceExtension = setup->presentFenceExtension;
                }
            }
#endif
            vulkan::AddQueueFamilyDetail(gpu.info, graphicsFamily, presents);
#if ORIGO_RHI_HAS_PRESENTATION
            if (presents)
            {
                vulkan::AddSwapchainRetirementDetail(gpu.info, presentFenceExtension);
            }
#endif
            candidates.push_back({{}, gpu.info, std::move(reasons), meshLimits});
        }
        adapters = std::move(fresh);
        return candidates;
    }

    std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
    vulkan::Instance::CreateDevice(uint32_t index, const detail::SurfaceBackend* surface)
    {
        return CreateDevice(index, surface, nullptr);
    }

    std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
    vulkan::Instance::CreateBindlessDevice(uint32_t index, const detail::SurfaceBackend* surface,
                                           const BindlessDesc& request)
    {
        return CreateDevice(index, surface, &request);
    }

    std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
    vulkan::Instance::CreateDevice(uint32_t index,
                                   [[maybe_unused]] const detail::SurfaceBackend* surface,
                                   const BindlessDesc* request)
    {
        const auto& gpu = adapters[index];
        std::optional<BindlessInfo> bindlessInfo;
        auto graphicsFamily = gpu.graphicsQueueFamilyIndex;
        if (request)
        {
            AdapterRejection rejection;
            CheckGraphicsCapabilities(gpu, rejection.reasons);
            if (gpu.apiVersion >= VK_API_VERSION_1_4)
            {
                auto support = QueryBindless(gpu.handle, *request, rejection.reasons);
                if (auto* error = std::get_if<RhiError>(&support))
                {
                    return std::move(*error);
                }
                bindlessInfo = std::get<BindlessInfo>(support);
                graphicsFamily = FindGraphicsComputeQueue(gpu.handle);
                if (!graphicsFamily)
                {
                    rejection.reasons.emplace_back("no graphics and compute queue family");
                }
            }
            if (!rejection.reasons.empty())
            {
                return rejection;
            }
        }
        std::vector<const char*> deviceExtensions;
        void* additionalFeatures = nullptr;
#if ORIGO_RHI_HAS_PRESENTATION
        const char* presentFenceExtension = nullptr;
        VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
        if (surface)
        {
            const auto& target = static_cast<const vulkan::Surface&>(*surface);
            // Enumeration keeps no presentation setup. Probe again for the queue family,
            // swapchain support and present fences, which may have changed with the window.
            AdapterRejection rejection;
            auto probed = vulkan::ProbePresentation(gpu, target.surface, this->extensions,
                                                    rejection.reasons, request != nullptr);
            if (auto* error = std::get_if<RhiError>(&probed))
            {
                return std::move(*error);
            }
            if (!std::holds_alternative<vulkan::PresentationSetup>(probed))
            {
                return rejection;
            }
            const auto& setup = std::get<vulkan::PresentationSetup>(probed);
            graphicsFamily = setup.queueFamilyIndex;
            deviceExtensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
            presentFenceExtension = setup.presentFenceExtension;
            if (presentFenceExtension)
            {
                deviceExtensions.push_back(presentFenceExtension);
                maintenance.swapchainMaintenance1 = VK_TRUE;
                additionalFeatures = &maintenance;
            }
        }
#endif
        if (!graphicsFamily)
        {
            return RhiError{"create device", gpu.info.name + ": no graphics queue family", {}};
        }

        auto state = std::make_unique<vulkan::Device>();
        auto& queue = state->graphics;
        queue.familyIndex = *graphicsFamily;
        if (bindlessInfo)
        {
            deviceExtensions.push_back(VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME);
        }
        VkPhysicalDeviceMeshShaderFeaturesEXT mesh{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT};
        if (bindlessInfo && bindlessInfo->meshShader)
        {
            deviceExtensions.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
            mesh.meshShader = VK_TRUE;
            mesh.pNext = additionalFeatures;
            additionalFeatures = &mesh;
        }
        auto created =
            CreateGraphicsDevice(gpu, queue.familyIndex, deviceExtensions, additionalFeatures,
                                 bindlessInfo.has_value(), state->shaderDrawParameters);
        if (auto* error = std::get_if<RhiError>(&created))
        {
            return std::move(*error);
        }
        state->gpu = gpu.handle;
        state->device = std::get<VkDevice>(created);
        auto adapter = gpu.info;
        state->adapterName = adapter.name;
#if ORIGO_RHI_HAS_PRESENTATION
        state->presentFenceExtension = presentFenceExtension;
        SetQueueDetails(adapter, queue.familyIndex, surface != nullptr, presentFenceExtension);
#else
        SetQueueDetails(adapter, queue.familyIndex);
#endif
        if (auto error = state->InitializeAllocator(instance.get()))
        {
            return std::move(*error);
        }
        VkPhysicalDeviceVulkan13Properties vulkan13{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        VkPhysicalDeviceVulkan12Properties vulkan12{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES, &vulkan13};
        properties.pNext = &vulkan12;
        vkGetPhysicalDeviceProperties2(gpu.handle, &properties);
        const auto& limits = properties.properties.limits;
        state->maxPerStageResources = limits.maxPerStageResources;
        state->maxPerStageUpdateAfterBindResources = vulkan12.maxPerStageUpdateAfterBindResources;
        state->computeLimits = {
            {limits.maxComputeWorkGroupSize[0], limits.maxComputeWorkGroupSize[1],
             limits.maxComputeWorkGroupSize[2]},
            limits.maxComputeWorkGroupInvocations,
            {limits.maxComputeWorkGroupCount[0], limits.maxComputeWorkGroupCount[1],
             limits.maxComputeWorkGroupCount[2]}};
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
        std::unique_ptr<Bindless> bindless;
        if (bindlessInfo)
        {
            bindless = std::make_unique<Bindless>(*state, *bindlessInfo);
            if (auto error = bindless->Initialize())
            {
                return std::move(*error);
            }
        }
        return detail::CreatedDevice{std::move(state), std::move(adapter), std::move(bindless)};
    }
}
