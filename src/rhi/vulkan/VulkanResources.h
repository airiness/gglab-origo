#pragma once

#include "Backend.h"

#include <vulkan/vulkan_core.h>

#include <vector>

struct VmaAllocation_T;

namespace origo::rhi::vulkan
{
    constexpr VkImageUsageFlags kColorTargetUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

    struct Device;

    struct Image final : detail::TextureBackend
    {
        explicit Image(Device& owner) : owner(owner) {}
        ~Image() override;

        Device& owner;
        VkImage image = VK_NULL_HANDLE;
        VkImageView borrowedView = VK_NULL_HANDLE;
        std::vector<VkImageView> attachmentViews;
        uint32_t mipCount = 1;

        [[nodiscard]] VkImageView AttachmentView(TextureSubresource subresource) const
        {
            return borrowed ? borrowedView
                            : attachmentViews[detail::SubresourceIndex(mipCount, subresource)];
        }
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        VmaAllocation_T* allocation = nullptr;
        bool borrowed = false;
    };

    struct Buffer final : detail::BufferBackend
    {
        std::optional<RhiError> Write(uint64_t offset, std::span<const std::byte> bytes) override;
        explicit Buffer(Device& owner) : owner(owner) {}
        ~Buffer() override;

        std::variant<std::span<const std::byte>, RhiError> Map(uint64_t offset, size_t size,
                                                               RhiErrorKind& failureKind) override;
        void Unmap() override;

        Device& owner;
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation_T* allocation = nullptr;
    };
}
