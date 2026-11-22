#pragma once

#include <origo/rhi/Buffer.h>
#include <origo/rhi/Texture.h>

#include <array>
#include <optional>
#include <variant>

namespace origo::rhi
{
    class Queue;

    enum class PipelineStage
    {
        None,
        ColorAttachmentOutput,
        Copy,
        Host
    };

    enum class Access
    {
        None,
        ColorAttachmentWrite,
        CopyRead,
        CopyWrite,
        HostRead
    };

    struct AccessScope
    {
        PipelineStage stage;
        Access access;
    };

    enum class ImageLayout
    {
        Undefined,
        ColorAttachment,
        // Offscreen textures only.
        CopySource,
        // Acquired swapchain images only.
        Present
    };

    struct TextureTransition
    {
        ImageLayout before;
        ImageLayout after;
        AccessScope source;
        AccessScope destination;
    };

    class CommandList
    {
    public:
        CommandList(CommandList&& other) noexcept;
        // Drops an unsubmitted list. Call Queue::Cancel to settle its reservation explicitly.
        ~CommandList();

        // The caller supplies resource layouts and access scopes.
        [[nodiscard]] std::optional<RhiError> Barrier(const Texture& texture,
                                                      const TextureTransition& transition);
        [[nodiscard]] std::optional<RhiError> Barrier(Buffer& buffer, AccessScope source,
                                                      AccessScope destination);
        [[nodiscard]] std::optional<RhiError> BeginRendering(const Texture& target,
                                                             const std::array<float, 4>& color);
        [[nodiscard]] std::optional<RhiError> EndRendering();
        [[nodiscard]] std::variant<ReadbackRecord, RhiError>
        CopyTextureToBuffer(const Texture& source, Buffer& destination, BufferImageLayout layout);

    private:
        friend class Queue;
        explicit CommandList(Queue& queue) : m_Queue(&queue) {}
        [[nodiscard]] std::optional<RhiError> CheckRecording(const char* operation,
                                                             bool insideRendering) const;

        Queue* m_Queue;
    };
}
