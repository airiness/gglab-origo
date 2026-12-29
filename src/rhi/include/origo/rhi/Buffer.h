#pragma once

#include <origo/core/EnumFlags.h>
#include <origo/rhi/Texture.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace origo::rhi
{
    enum class MemoryUsage
    {
        GpuOnly,
        Upload,
        // The GPU reads directly from the CPU-written allocation.
        Dynamic,
        Readback
    };

    enum class BufferUsage : uint32_t
    {
        None = 0,
        CopySource = 1u << 0,
        CopyDestination = 1u << 1,
        ShaderRead = 1u << 2,
        ShaderReadWrite = 1u << 3,
        ConstantBuffer = 1u << 4,
        IndirectArgument = 1u << 5
    };

    ORIGO_DEFINE_ENUM_FLAG_OPERATORS(BufferUsage);

    struct BufferDesc
    {
        uint64_t sizeBytes = 0;
        MemoryUsage memoryUsage = MemoryUsage::GpuOnly;
        BufferUsage usage = BufferUsage::None;
        std::string debugName;
    };

    // A half-open byte range within a buffer.
    struct BufferRange
    {
        uint64_t offsetBytes = 0;
        uint64_t sizeBytes = 0;
        bool operator==(const BufferRange&) const = default;
    };

    struct BufferCopyRegion
    {
        uint64_t sourceOffsetBytes = 0;
        uint64_t destinationOffsetBytes = 0;
        uint64_t sizeBytes = 0;
    };

    struct BufferImageLayout
    {
        uint64_t offsetBytes = 0;
        uint32_t rowPitchBytes = 0;
    };

    struct TextureReadbackInfo
    {
        TextureDesc texture;
        BufferImageLayout layout;
        TextureSubresource subresource;
        Extent2D extent;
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

        [[nodiscard]] uint64_t GetOffsetBytes() const { return m_OffsetBytes; }
        [[nodiscard]] std::optional<TextureReadbackInfo> GetTextureCopy() const;
        // These accessors require a texture copy.
        [[nodiscard]] TextureDesc GetTextureDesc() const;
        [[nodiscard]] BufferImageLayout GetLayout() const;
        // Starts at GetOffsetBytes(). For textures, only the texel bytes in each row are defined.
        [[nodiscard]] std::span<const std::byte> GetBytes() const { return m_Bytes; }

    private:
        friend class Device;
        ReadbackBufferMapping(detail::DeviceResources& resources, BufferHandle handle,
                              uint64_t offsetBytes, std::optional<TextureReadbackInfo> textureCopy,
                              std::span<const std::byte> bytes);

        detail::DeviceResources* m_Resources;
        BufferHandle m_Handle;
        uint64_t m_OffsetBytes;
        std::optional<TextureReadbackInfo> m_TextureCopy;
        std::span<const std::byte> m_Bytes;
    };
}
