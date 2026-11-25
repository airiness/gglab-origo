#pragma once

#include <origo/rhi/ResourceHandle.h>

#include <cstdint>

namespace origo::rhi
{
    namespace detail
    {
        struct DeviceResources;
    }

    // Created textures are Rgba8Unorm. A swapchain may also report the other formats.
    enum class TextureFormat
    {
        Rgba8Unorm,
        Rgba8Srgb,
        Bgra8Unorm,
        Bgra8Srgb
    };

    struct TextureDesc
    {
        uint32_t width = 0;
        uint32_t height = 0;
        TextureFormat format = TextureFormat::Rgba8Unorm;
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
