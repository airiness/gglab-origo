#pragma once

#include "Backend.h"
#include "VulkanAdapters.h"

namespace origo::rhi::vulkan
{
    struct Instance final : detail::InstanceBackend
    {
        ~Instance() override;

        const std::vector<BackendDetail>& GetBackendDetails() const override { return details; }
        std::variant<std::vector<AdapterCandidate>, RhiError>
        Enumerate(const detail::SurfaceBackend* surface) override;
        std::variant<std::vector<AdapterCandidate>, RhiError>
        EnumerateBindless(const detail::SurfaceBackend* surface,
                          const BindlessDesc& request) override;
        std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
        CreateDevice(uint32_t index, const detail::SurfaceBackend* surface) override;
        std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
        CreateBindlessDevice(uint32_t index, const detail::SurfaceBackend* surface,
                             const BindlessDesc& request) override;
#if ORIGO_RHI_HAS_PRESENTATION
        std::variant<std::unique_ptr<detail::SurfaceBackend>, RhiError>
        CreateSurface(const detail::WindowBorrow& window) override;
#endif
        void RetainNativeUntilExit() override { retainUntilExit = true; }

        UniqueInstance instance;
        std::vector<BackendDetail> details;
#if ORIGO_RHI_HAS_PRESENTATION
        std::vector<const char*> extensions;
#endif
        std::vector<PhysicalAdapter> adapters;
        bool retainUntilExit = false;

    private:
        std::variant<std::vector<AdapterCandidate>, RhiError>
        EnumerateAdapters(const detail::SurfaceBackend* surface, const BindlessDesc* request);
        std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
        CreateDevice(uint32_t index, const detail::SurfaceBackend* surface,
                     const BindlessDesc* request);
    };

#if ORIGO_RHI_HAS_PRESENTATION
    // Some window systems share a binding that cannot survive destruction of a predecessor.
    enum class SwapchainReplacement
    {
        Overlap,
        Serial
    };

    [[nodiscard]] SwapchainReplacement GetPlatformSwapchainReplacement();

    struct Surface final : detail::SurfaceBackend
    {
        explicit Surface(Instance& owner) : owner(owner) {}
        ~Surface() override;

        Instance& owner;
        SwapchainReplacement replacement = GetPlatformSwapchainReplacement();
        VkSurfaceKHR surface = VK_NULL_HANDLE;
    };

    // The platform supplies a name with static storage and consumes the window synchronously.
    [[nodiscard]] const char* GetPlatformSurfaceExtension();
    [[nodiscard]] std::variant<VkSurfaceKHR, RhiError>
    CreatePlatformSurface(VkInstance instance, const detail::WindowBorrow& window);
#endif
}
