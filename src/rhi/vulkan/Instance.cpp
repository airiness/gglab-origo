#include "SurfaceSupport.h"
#include "VulkanDevice.h"
#include "VulkanGraphics.h"
#include "VulkanInstance.h"

#include <origo/core/Platform.h>

#include <atomic>
#include <format>
#include <utility>

namespace origo::rhi
{
    namespace
    {
        // Numbers enumerations across all instances, so an id from another instance never matches.
        uint64_t TakeEnumerationNumber()
        {
            static std::atomic<uint64_t> next{1};
            return next.fetch_add(1, std::memory_order_relaxed);
        }
    }

    std::variant<vulkan::PhysicalAdapter, RhiError>
    Instance::State::FindAdapter(const AdapterId& id) const
    {
        if (id.m_Enumeration != enumeration || id.m_Index >= adapters.size())
        {
            return RhiError{
                "adapter lookup", "the adapter is not from this instance's latest enumeration", {}};
        }
        return adapters[id.m_Index];
    }

    Instance::State::~State()
    {
        ORIGO_DEV_ASSERT(ownerThread == std::this_thread::get_id());
        ORIGO_DEV_ASSERT(borrowers.live == 0);
        if (retainUntilExit)
        {
            instance.release();
        }
    }

    Instance::Instance(std::unique_ptr<State> state) : m_State(std::move(state))
    {
    }
    Instance::Instance(Instance&&) noexcept = default;
    Instance::~Instance() = default;

    std::variant<Instance, RhiError> Instance::Create(const InstanceDesc& desc)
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
        auto state = std::make_unique<State>();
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
        return Instance(std::move(state));
    }

    ApiVersion Instance::GetLoaderVersion() const
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        return m_State->loaderVersion;
    }

    std::variant<std::vector<AdapterCandidate>, RhiError>
    Instance::EnumerateAdapters(const AdapterQuery& query)
    {
        ORIGO_DEV_ASSERT(m_State->ownerThread == std::this_thread::get_id());
        if (query.colorReadback && !vulkan::IsColorTexture(*query.colorReadback))
        {
            return vulkan::UsageError("enumerate adapters",
                                      "unsupported readback texture description");
        }
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        if (query.surface)
        {
            const auto& target = *query.surface->m_State;
            ORIGO_DEV_ASSERT(&*target.instance == m_State.get());
            surface = target.surface;
        }
        auto enumerated = vulkan::EnumeratePhysicalAdapters(m_State->instance.get());
        if (auto* error = std::get_if<RhiError>(&enumerated))
        {
            return std::move(*error);
        }

        auto& adapters = std::get<std::vector<vulkan::PhysicalAdapter>>(enumerated);
        const uint64_t enumeration = TakeEnumerationNumber();
        std::vector<AdapterCandidate> candidates;
        candidates.reserve(adapters.size());
        for (uint32_t index = 0; index < adapters.size(); ++index)
        {
            auto& gpu = adapters[index];
            std::vector<std::string> reasons;
            vulkan::CheckGraphicsCapabilities(gpu, reasons);
            if (reasons.empty() && query.colorReadback)
            {
                if (auto error = vulkan::CheckColorReadback(gpu, *query.colorReadback, reasons))
                {
                    return std::move(*error);
                }
            }
            std::optional<uint32_t> presentFamily;
            const char* presentFenceExtension = nullptr;
            if (reasons.empty() && surface)
            {
                const auto probed =
                    vulkan::ProbePresentation(gpu, surface, m_State->extensions, reasons);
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
            candidates.push_back({AdapterId(enumeration, index), gpu.info, std::move(reasons)});
        }
        m_State->adapters = std::move(adapters);
        m_State->enumeration = enumeration;
        return candidates;
    }
}
