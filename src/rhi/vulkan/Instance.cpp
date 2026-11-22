#include "VulkanInstance.h"

#include "SurfaceSupport.h"
#include "VulkanDevice.h"

#include <origo/core/Platform.h>

#include <cstdio>
#include <format>
#include <utility>

namespace origo::rhi
{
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
                return RhiError{"vkEnumerateInstanceVersion", "Loader query failed", result};
            }
        }
        auto state = std::make_unique<vulkan::Instance>();
        state->loaderVersion = vulkan::UnpackVersion(version);
        if (version < VK_API_VERSION_1_4)
        {
            const auto& loader = state->loaderVersion;
            return RhiError{"loader version",
                            std::format("Vulkan 1.4 required, found {}.{}.{}", loader.major,
                                        loader.minor, loader.patch),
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
                            result};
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
            vulkan::CheckGraphicsCapabilities(gpu, reasons);
            if (reasons.empty() && colorReadback)
            {
                if (auto error = vulkan::CheckColorReadback(gpu, *colorReadback, reasons))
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
}
