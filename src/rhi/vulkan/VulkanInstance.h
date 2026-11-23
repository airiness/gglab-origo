#pragma once

#include "../Backend.h"
#include "VulkanAdapters.h"

namespace origo::rhi::vulkan
{
    struct Instance final : detail::InstanceBackend
    {
        ~Instance() override;

        const std::vector<BackendDetail>& GetBackendDetails() const override { return details; }
        std::variant<std::vector<AdapterCandidate>, RhiError>
        Enumerate(const detail::SurfaceBackend* surface,
                  const std::optional<TextureDesc>& colorReadback) override;
        std::variant<detail::CreatedDevice, AdapterRejection, RhiError>
        CreateDevice(uint32_t index, const detail::SurfaceBackend* surface,
                     const std::optional<TextureDesc>& colorReadback) override;
        std::variant<std::unique_ptr<detail::SurfaceBackend>, RhiError>
        CreateSurface(Win32WindowHandle window) override;
        void RetainNativeUntilExit() override { retainUntilExit = true; }

        UniqueInstance instance;
        std::vector<BackendDetail> details;
        std::vector<const char*> extensions;
        std::vector<PhysicalAdapter> adapters;
        bool retainUntilExit = false;
    };

    struct Surface final : detail::SurfaceBackend
    {
        explicit Surface(Instance& owner) : owner(owner) {}
        ~Surface() override;

        Instance& owner;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
    };

    // The platform's surface source defines it.
    [[nodiscard]] const char* GetPlatformSurfaceExtension();
}
