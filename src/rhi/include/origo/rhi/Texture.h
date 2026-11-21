#pragma once

#include <cstdint>
#include <memory>

namespace origo::rhi
{
    enum class TextureFormat
    {
        Rgba8Unorm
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

        struct State;
        explicit Texture(std::shared_ptr<State> state);
        std::shared_ptr<State> m_State;
    };
}
