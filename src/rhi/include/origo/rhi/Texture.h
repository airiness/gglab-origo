#pragma once

#include <origo/core/EnumFlags.h>
#include <origo/rhi/ResourceHandle.h>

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

    struct TextureDesc
    {
        uint32_t width = 0;
        uint32_t height = 0;
        TextureFormat format = TextureFormat::Rgba8Unorm;
        TextureUsage usage = TextureUsage::ColorAttachment | TextureUsage::CopySource;
        std::string debugName;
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
