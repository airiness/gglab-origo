#pragma once

#include <origo/core/EnumFlags.h>
#include <origo/rhi/ResourceHandle.h>

#include <algorithm>
#include <cstdint>
#include <string>

namespace origo::rhi
{
    namespace detail
    {
        struct DeviceResources;
    }

    // Offscreen textures use Rgba8Unorm or D32Float. Swapchains can report other color formats.
    enum class TextureFormat
    {
        Rgba8Unorm,
        Rgba8Srgb,
        Bgra8Unorm,
        Bgra8Srgb,
        D32Float
    };

    inline constexpr float kReverseZClearDepth = 0.0f;
    inline constexpr uint32_t kRgba8BytesPerTexel = 4;

    // Texel bytes only; the row pitch of a copy can include additional padding.
    [[nodiscard]] constexpr uint64_t GetRgba8RowBytes(uint32_t width)
    {
        return uint64_t{width} * kRgba8BytesPerTexel;
    }

    enum class TextureUsage : uint32_t
    {
        None = 0,
        ColorAttachment = 1u << 0,
        CopySource = 1u << 1,
        CopyDestination = 1u << 2,
        Sampled = 1u << 3,
        DepthAttachment = 1u << 4
    };

    ORIGO_DEFINE_ENUM_FLAG_OPERATORS(TextureUsage);

    struct Extent2D
    {
        uint32_t width = 0;
        uint32_t height = 0;

        bool operator==(const Extent2D&) const = default;
    };

    struct TextureDesc
    {
        uint32_t width = 0;
        uint32_t height = 0;
        TextureFormat format = TextureFormat::Rgba8Unorm;
        TextureUsage usage = TextureUsage::ColorAttachment | TextureUsage::CopySource;
        std::string debugName;
        uint32_t mipCount = 1;
        uint32_t layerCount = 1;
    };

    // Requires a valid mip index for the texture description.
    [[nodiscard]] constexpr Extent2D GetMipExtent(const TextureDesc& desc, uint32_t mip)
    {
        return {std::max(1u, desc.width >> mip), std::max(1u, desc.height >> mip)};
    }

    struct TextureSubresource
    {
        uint32_t mip = 0;
        uint32_t layer = 0;
        bool operator==(const TextureSubresource&) const = default;
    };

    struct TextureSubresourceRange
    {
        uint32_t firstMip = 0;
        uint32_t mipCount = 1;
        uint32_t firstLayer = 0;
        uint32_t layerCount = 1;
    };

    struct TextureAttachment
    {
        TextureHandle texture;
        TextureSubresource subresource;
    };

    class OwnedTexture
    {
    public:
        OwnedTexture() = default;
        OwnedTexture(OwnedTexture&& other) noexcept;
        OwnedTexture& operator=(OwnedTexture&& other) noexcept;
        ~OwnedTexture();

        [[nodiscard]] TextureHandle GetHandle() const { return m_Handle; }
        void Reset() noexcept;

    private:
        friend class Device;

        OwnedTexture(detail::DeviceResources& resources, TextureHandle handle);
        detail::DeviceResources* m_Resources = nullptr;
        TextureHandle m_Handle;
    };
}
