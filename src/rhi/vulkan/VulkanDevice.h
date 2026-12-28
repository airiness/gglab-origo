#pragma once

#include "Backend.h"
#include "VulkanQueue.h"

#include <vulkan/vulkan_core.h>

#include <string>

struct VmaAllocator_T;

namespace origo::rhi::vulkan
{
    struct Device final : detail::DeviceBackend
    {
        ~Device() override;
        [[nodiscard]] std::optional<RhiError> InitializeAllocator(VkInstance instance);

        detail::QueueBackend& Graphics() override { return graphics; }
        detail::ComputeLimits GetComputeLimits() const override { return computeLimits; }
        Extent2D MaxColorExtent() const override { return maxColorExtent; }
        uint64_t MaxBufferSize() const override { return maxBufferSize; }
        uint32_t CopyRowAlignment() const override { return kRgba8BytesPerTexel; }
        uint32_t CopyOffsetAlignment() const override { return kRgba8BytesPerTexel; }
        uint32_t MaxCopyRowPitch() const override;
        std::variant<std::unique_ptr<detail::TextureBackend>, RhiError>
        CreateTexture(const TextureDesc& desc) override;
        std::variant<std::unique_ptr<detail::BufferBackend>, RhiError>
        CreateBuffer(const BufferDesc& desc) override;
#if ORIGO_RHI_HAS_WIN32_SURFACE
        std::variant<std::unique_ptr<detail::SwapchainBackend>, RhiError>
        CreateSwapchain(detail::SurfaceBackend& surface, const SwapchainDesc& desc) override;
#endif

        void RetainNativeUntilExit() override { retainNative = true; }

        VkPhysicalDevice gpu = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VmaAllocator_T* allocator = nullptr;
        std::string adapterName;
        Extent2D maxColorExtent{};
        uint64_t maxBufferSize = 0;
        bool shaderDrawParameters = false;
        uint32_t maxPerStageResources = 0;
        uint32_t maxPerStageUpdateAfterBindResources = 0;
        detail::ComputeLimits computeLimits{};
        bool retainNative = false;
#if ORIGO_RHI_HAS_WIN32_SURFACE
        const char* presentFenceExtension = nullptr;
#endif
        GraphicsQueue graphics{*this};
    };
}
