#pragma once

#include "../Backend.h"
#include "VulkanFaultPlan.h"
#include "VulkanGraphics.h"

namespace origo::rhi::vulkan
{
    constexpr VkImageUsageFlags kColorTargetUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

    [[nodiscard]] std::optional<RhiError> CheckColorReadback(const PhysicalAdapter& gpu,
                                                             const TextureDesc& desc,
                                                             std::vector<std::string>& reasons);
    [[nodiscard]] RhiError Error(const char* operation, const char* message, VkResult result,
                                 bool executionUnknown = false);

    struct Device;

    struct ColorImage final : detail::TextureBackend
    {
        explicit ColorImage(Device& owner) : owner(owner) {}
        ~ColorImage() override;

        Device& owner;
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        bool borrowed = false;
    };

    struct ReadbackBuffer final : detail::BufferBackend
    {
        explicit ReadbackBuffer(Device& owner) : owner(owner) {}
        ~ReadbackBuffer() override;

        std::variant<std::span<const std::byte>, RhiError> Map(uint64_t offset,
                                                               size_t size) override;
        void Unmap() override;

        Device& owner;
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        bool coherent = false;
    };

    struct GraphicsCommands final : detail::CommandStorage
    {
        explicit GraphicsCommands(Device& owner) : owner(owner) {}
        ~GraphicsCommands() override;

        std::optional<RhiError> Reset() override;
        std::optional<RhiError> Begin() override;
        std::optional<RhiError> End() override;
        void Barrier(detail::TextureBackend& texture, const TextureTransition& transition) override;
        void Barrier(detail::BufferBackend& buffer, AccessScope source,
                     AccessScope destination) override;
        void BeginClear(detail::TextureBackend& texture, const TextureDesc& desc,
                        const std::array<float, 4>& color) override;
        void EndClear() override;
        void Copy(detail::TextureBackend& texture, const TextureDesc& desc,
                  detail::BufferBackend& buffer, BufferImageLayout layout) override;

        Device& owner;
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer commands = VK_NULL_HANDLE;
    };

    struct GraphicsQueue final : detail::QueueBackend
    {
        explicit GraphicsQueue(Device& owner) : owner(owner) {}

        std::variant<std::unique_ptr<detail::CommandStorage>, RhiError> CreateStorage() override;
        std::variant<uint64_t, RhiError> Query() override;
        std::variant<CompletionStatus, RhiError> Wait(uint64_t value, uint64_t timeoutNs,
                                                      detail::WaitKind kind,
                                                      const char* context) override;
        RhiError DescribeTimeout(const char* context) const override;
        std::variant<std::monostate, detail::NativeNotEnqueued, RhiError>
        Submit(detail::CommandStorage& commands, uint64_t value, const detail::SubmissionSync* sync,
               const char* context) override;

        Device& owner;
        VkQueue queue = VK_NULL_HANDLE;
        VkSemaphore timeline = VK_NULL_HANDLE;
        uint32_t familyIndex = 0;
    };

    struct SwapchainSync final : detail::SubmissionSync
    {
        PresentSync native{};
    };

    struct Device final : detail::DeviceBackend
    {
        ~Device() override;

        detail::QueueBackend& Graphics() override { return graphics; }
        Extent2D MaxColorExtent() const override { return maxColorExtent; }
        uint64_t MaxBufferSize() const override { return maxBufferSize; }
        uint32_t CopyRowAlignment() const override { return detail::kRgba8BytesPerTexel; }
        uint32_t CopyOffsetAlignment() const override { return detail::kRgba8BytesPerTexel; }
        uint32_t MaxCopyRowPitch() const override;
        std::variant<std::unique_ptr<detail::TextureBackend>, RhiError>
        CreateTexture(const TextureDesc& desc) override;
        std::variant<std::unique_ptr<detail::BufferBackend>, RhiError>
        CreateReadbackBuffer(uint64_t size) override;
        std::variant<std::unique_ptr<detail::SwapchainBackend>, RhiError>
        CreateSwapchain(detail::SurfaceBackend& surface, const SwapchainDesc& desc) override;

        void RetainNativeUntilExit() override { retainNative = true; }
        void DisableSimulation() override;
        [[nodiscard]] std::optional<VkResult> Simulate([[maybe_unused]] FaultOperation operation,
                                                       [[maybe_unused]] const char* api,
                                                       [[maybe_unused]] const char* context,
                                                       [[maybe_unused]] uint64_t value)
        {
#if ORIGO_DEVELOPMENT_BUILD
            return faults.TryInject(operation, api, context, value);
#else
            return {};
#endif
        }

        VkPhysicalDevice gpu = VK_NULL_HANDLE;
        VkDevice device = VK_NULL_HANDLE;
        VkPhysicalDeviceMemoryProperties memory{};
        std::string adapterName;
        Extent2D maxColorExtent{};
        uint64_t maxBufferSize = 0;
        bool retainNative = false;
        const char* presentFenceExtension = nullptr;
#if ORIGO_DEVELOPMENT_BUILD
        FaultPlan faults;
#endif
        GraphicsQueue graphics{*this};
    };
}
