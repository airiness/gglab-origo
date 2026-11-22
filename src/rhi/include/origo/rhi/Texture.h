#pragma once

#include <cstdint>
#include <memory>

namespace origo::rhi
{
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

    class Texture
    {
    public:
        Texture(Texture&&) noexcept;
        ~Texture();

        [[nodiscard]] TextureDesc GetDesc() const;

    private:
        friend class Device;
        friend class CommandList;
        friend class Swapchain;

        struct State;
        explicit Texture(std::shared_ptr<State> state);
        std::shared_ptr<State> m_State;
    };
}
