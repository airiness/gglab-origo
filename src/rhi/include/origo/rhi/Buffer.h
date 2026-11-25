#pragma once

#include <origo/core/EnumFlags.h>
#include <origo/rhi/Texture.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace origo::rhi
{
    enum class MemoryUsage
    {
        GpuOnly,
        Upload,
        Dynamic,
        Readback
    };

    enum class BufferUsage : uint32_t
    {
        None = 0,
        CopySource = 1u << 0,
        CopyDestination = 1u << 1
    };
}

namespace origo::core
{
    template <> inline constexpr bool kEnableEnumFlags<rhi::BufferUsage> = true;
}

namespace origo::rhi
{
    ORIGO_DEFINE_ENUM_FLAG_OPERATORS(BufferUsage);

    struct BufferDesc
    {
        uint64_t sizeBytes = 0;
        MemoryUsage memoryUsage = MemoryUsage::GpuOnly;
        BufferUsage usage = BufferUsage::None;
        std::string debugName;
    };

    struct BufferImageLayout
    {
        uint64_t offsetBytes = 0;
        uint32_t rowPitchBytes = 0;
    };

    class ReadbackRecord
    {
    private:
        friend class CommandList;
        friend class Device;

        ReadbackRecord(BufferHandle buffer, uint64_t serial) : m_Buffer(buffer), m_Serial(serial) {}

        BufferHandle m_Buffer;
        uint64_t m_Serial;
    };

    class OwnedBuffer
    {
    public:
        OwnedBuffer() = default;
        OwnedBuffer(OwnedBuffer&& other) noexcept;
        OwnedBuffer& operator=(OwnedBuffer&& other) noexcept;
        ~OwnedBuffer();

        [[nodiscard]] BufferHandle GetHandle() const { return m_Handle; }
        void Reset() noexcept;

    private:
        friend class Device;

        OwnedBuffer(detail::DeviceResources& resources, BufferHandle handle);
        detail::DeviceResources* m_Resources = nullptr;
        BufferHandle m_Handle;
    };

    class ReadbackBufferMapping
    {
    public:
        ReadbackBufferMapping(ReadbackBufferMapping&&) noexcept;
        ~ReadbackBufferMapping();

        [[nodiscard]] TextureDesc GetTextureDesc() const;
        [[nodiscard]] BufferImageLayout GetLayout() const;
        // Starts at GetLayout().offsetBytes. Only the texel bytes within each row are defined.
        [[nodiscard]] std::span<const std::byte> GetBytes() const { return m_Bytes; }

    private:
        friend class Device;
        ReadbackBufferMapping(detail::DeviceResources& resources, BufferHandle handle,
                              TextureDesc texture, BufferImageLayout layout,
                              std::span<const std::byte> bytes);

        detail::DeviceResources* m_Resources;
        BufferHandle m_Handle;
        TextureDesc m_Texture;
        BufferImageLayout m_Layout;
        std::span<const std::byte> m_Bytes;
    };
}
