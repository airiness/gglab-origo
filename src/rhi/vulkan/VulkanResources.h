#pragma once

#include "Backend.h"

#include <vulkan/vulkan_core.h>

namespace origo::rhi::vulkan
{
    constexpr VkImageUsageFlags kColorTargetUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

    [[nodiscard]] std::optional<uint32_t>
    FindMemoryType(const VkPhysicalDeviceMemoryProperties& memory, uint32_t allowedTypes,
                   VkMemoryPropertyFlags required);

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
}
