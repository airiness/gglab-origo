#pragma once

#include <origo/rhi/Buffer.h>
#include <origo/rhi/RhiError.h>

#include <array>
#include <optional>
#include <variant>

namespace origo::rhi
{
    class Queue;
    class AcquiredImage;

    namespace detail
    {
        struct BindingAccess;
        struct TextureSlot;
    }

    enum class PipelineStage
    {
        None,
        ColorAttachmentOutput,
        Copy,
        Host,
        VertexShader,
        FragmentShader,
        ComputeShader
    };

    enum class Access
    {
        None,
        ColorAttachmentWrite,
        CopyRead,
        CopyWrite,
        HostRead,
        ShaderRead,
        ShaderReadWrite,
        ConstantRead
    };

    struct AccessScope
    {
        // A stage can order execution even when no memory access is specified.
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
        Present,
        // Offscreen textures only.
        CopyDestination,
        ShaderReadOnly
    };

    struct TextureTransition
    {
        ImageLayout before;
        ImageLayout after;
        // An execution-only scope (nonempty stage, Access::None) requires Undefined layout.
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
        [[nodiscard]] std::optional<RhiError> Barrier(TextureHandle texture,
                                                      const TextureTransition& transition);
        [[nodiscard]] std::optional<RhiError> Barrier(const AcquiredImage& image,
                                                      const TextureTransition& transition);
        [[nodiscard]] std::optional<RhiError> Barrier(BufferHandle buffer, AccessScope source,
                                                      AccessScope destination);
        [[nodiscard]] std::optional<RhiError> BeginRendering(TextureHandle target,
                                                             const std::array<float, 4>& color);
        [[nodiscard]] std::optional<RhiError> BeginRendering(const AcquiredImage& image,
                                                             const std::array<float, 4>& color);
        [[nodiscard]] std::optional<RhiError> EndRendering();
        [[nodiscard]] std::optional<RhiError>
        CopyBuffer(BufferHandle source, BufferHandle destination, BufferCopyRegion region);
        [[nodiscard]] std::variant<ReadbackRecord, RhiError>
        CopyBufferToReadback(BufferHandle source, BufferHandle destination,
                             BufferCopyRegion region);
        // Copies the whole texture in CopyDestination or CopySource layout, respectively.
        [[nodiscard]] std::optional<RhiError> CopyBufferToTexture(BufferHandle source,
                                                                  TextureHandle destination,
                                                                  BufferImageLayout layout);
        [[nodiscard]] std::variant<ReadbackRecord, RhiError>
        CopyTextureToBuffer(TextureHandle source, BufferHandle destination,
                            BufferImageLayout layout);

    private:
        friend class Queue;
        friend struct detail::BindingAccess;
        explicit CommandList(Queue& queue) : m_Queue(&queue) {}
        [[nodiscard]] std::optional<RhiError> CheckRecording(const char* operation,
                                                             bool insideRendering) const;
        [[nodiscard]] detail::TextureSlot* ResolveTarget(TextureHandle texture,
                                                         const AcquiredImage* image) const;
        [[nodiscard]] std::optional<RhiError> RecordBarrier(TextureHandle texture,
                                                            const AcquiredImage* image,
                                                            const TextureTransition& transition);
        [[nodiscard]] std::optional<RhiError> RecordClear(TextureHandle texture,
                                                          const AcquiredImage* image,
                                                          const std::array<float, 4>& color);
        [[nodiscard]] std::variant<uint64_t, RhiError>
        RecordBufferCopy(BufferHandle source, BufferHandle destination, BufferCopyRegion region,
                         MemoryUsage destinationMemory, const char* operation);

        Queue* m_Queue;
    };
}
