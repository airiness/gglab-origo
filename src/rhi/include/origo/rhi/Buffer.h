#pragma once

#include <origo/rhi/RhiError.h>
#include <origo/rhi/Texture.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <variant>

namespace origo::rhi
{
    struct BufferImageLayout
    {
        uint64_t offsetBytes = 0;
        uint32_t rowPitchBytes = 0;
    };

    class ReadbackRecord
    {
    private:
        friend class CommandList;
        friend class Buffer;

        ReadbackRecord(uint64_t bufferId, uint64_t serial) : m_BufferId(bufferId), m_Serial(serial)
        {
        }

        uint64_t m_BufferId;
        uint64_t m_Serial;
    };

    class ReadbackBufferMapping;

    class Buffer
    {
    public:
        Buffer(Buffer&&) noexcept;
        ~Buffer();

        // The record must name the latest copy in a completed batch that included its host-read
        // barrier. The mapping borrows the whole buffer until its destructor unmaps it.
        [[nodiscard]] std::variant<ReadbackBufferMapping, RhiError>
        Map(const ReadbackRecord& record);

    private:
        friend class Device;
        friend class Queue;
        friend class CommandList;
        friend class ReadbackBufferMapping;

        struct State;
        explicit Buffer(std::shared_ptr<State> state);
        std::shared_ptr<State> m_State;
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
        friend class Buffer;
        ReadbackBufferMapping(std::shared_ptr<Buffer::State> state,
                              std::span<const std::byte> bytes);

        std::shared_ptr<Buffer::State> m_State;
        std::span<const std::byte> m_Bytes;
    };
}
