#pragma once

#include <origo/core/EnumFlags.h>
#include <origo/rhi/BindingArguments.h>
#include <origo/rhi/Buffer.h>
#include <origo/rhi/RhiError.h>
#include <origo/rhi/Texture.h>
#include <origo/rhi/Timestamp.h>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <variant>

namespace origo::rhi
{
    class Queue;
    class AcquiredImage;

    namespace detail
    {
        struct TextureSlot;
    }

    enum class PipelineStage : uint32_t
    {
        None = 0,
        ColorAttachmentOutput = 1u << 0,
        Copy = 1u << 1,
        Host = 1u << 2,
        VertexShader = 1u << 3,
        FragmentShader = 1u << 4,
        ComputeShader = 1u << 5,
        DepthTests = 1u << 6,
        MeshShader = 1u << 7,
        DrawIndirect = 1u << 8
    };

    ORIGO_DEFINE_ENUM_FLAG_OPERATORS(PipelineStage);

    [[nodiscard]] constexpr bool IsShaderReadStages(PipelineStage stages)
    {
        constexpr auto shaderStages = PipelineStage::VertexShader | PipelineStage::FragmentShader |
                                      PipelineStage::ComputeShader | PipelineStage::MeshShader;
        return stages != PipelineStage::None && (stages & shaderStages) == stages;
    }

    enum class Access
    {
        None,
        ColorAttachmentWrite,
        CopyRead,
        CopyWrite,
        HostRead,
        ShaderRead,
        ShaderReadWrite,
        ConstantRead,
        DepthAttachmentReadWrite,
        ColorAttachmentReadWrite,
        IndirectArgumentRead
    };

    struct AccessScope
    {
        // Any nonempty subset of the shader stages supports ShaderRead and ConstantRead.
        // A single stage can order execution even when no memory access is specified.
        PipelineStage stage;
        Access access;
        bool operator==(const AccessScope&) const = default;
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
        ShaderReadOnly,
        DepthAttachment
    };

    struct TextureTransition
    {
        ImageLayout before;
        ImageLayout after;
        // An execution-only scope (nonempty stage, Access::None) requires Undefined layout.
        AccessScope source;
        AccessScope destination;
    };

    // Rectangles use pixel coordinates measured from the top left of the color attachment.
    struct Viewport
    {
        float x;
        float y;
        float width;
        float height;
    };

    struct Scissor
    {
        uint32_t x;
        uint32_t y;
        uint32_t width;
        uint32_t height;
    };

    struct DrawArguments
    {
        uint32_t firstVertex = 0;
        uint32_t vertexCount = 0;
        uint32_t firstInstance = 0;
        uint32_t instanceCount = 1;
        Viewport viewport{};
        Scissor scissor{};
    };

    // The producer must respect MeshShaderLimits::groupCount and totalGroupCount.
    // Zero groups produce no geometry. The CPU does not inspect the GPU-written record.
    struct MeshIndirectRecord
    {
        uint32_t groupCountX;
        uint32_t groupCountY;
        uint32_t groupCountZ;
    };
    static_assert(sizeof(MeshIndirectRecord) == 3 * sizeof(uint32_t));

    struct DrawMeshIndirectArguments
    {
        BufferHandle buffer;
        uint64_t offsetBytes = 0;
        Viewport viewport{};
        Scissor scissor{};
    };

    enum class AttachmentLoadOp
    {
        Clear,
        Load,
        Discard
    };

    enum class AttachmentStoreOp
    {
        Store,
        Discard
    };

    struct ColorAttachmentOps
    {
        AttachmentLoadOp load = AttachmentLoadOp::Clear;
        AttachmentStoreOp store = AttachmentStoreOp::Store;
        std::array<float, 4> clearColor{};
    };

    struct DepthAttachment
    {
        TextureAttachment target;
        AttachmentLoadOp load = AttachmentLoadOp::Clear;
        AttachmentStoreOp store = AttachmentStoreOp::Store;
        float clearDepth = kReverseZClearDepth;
    };

    struct RenderingDesc
    {
        std::variant<TextureAttachment, std::reference_wrapper<const AcquiredImage>> color;
        ColorAttachmentOps colorOps;
        std::optional<DepthAttachment> depth;
    };

    class CommandList
    {
    public:
        CommandList(CommandList&& other) noexcept;
        // Drops an unsubmitted list. Call Queue::Cancel to settle its reservation explicitly.
        ~CommandList();

        // A single contiguous prefix per list. All three operations require rendering to be closed.
        [[nodiscard]] std::variant<TimestampRecording, RhiError>
        BeginTimestamps(TimestampPage& page, uint32_t count);
        [[nodiscard]] std::optional<RhiError> WriteTimestamp(TimestampRecording recording,
                                                             uint32_t index);
        [[nodiscard]] std::optional<RhiError> EndTimestamps(TimestampRecording recording);

        // The caller supplies resource layouts and access scopes. A texture source layout of
        // Undefined requires Access::None and can still carry a stage for execution ordering.
        [[nodiscard]] std::optional<RhiError> Barrier(TextureHandle texture,
                                                      const TextureTransition& transition);
        [[nodiscard]] std::optional<RhiError> Barrier(TextureHandle texture,
                                                      TextureSubresourceRange range,
                                                      const TextureTransition& transition);
        [[nodiscard]] std::optional<RhiError> Barrier(const AcquiredImage& image,
                                                      const TextureTransition& transition);
        [[nodiscard]] std::optional<RhiError> Barrier(BufferHandle buffer, AccessScope source,
                                                      AccessScope destination);
        // Handle-only attachments select mip 0, layer 0.
        // An optional D32 attachment matches the selected color extent and is cleared to zero.
        [[nodiscard]] std::optional<RhiError>
        BeginRendering(TextureHandle target, const std::array<float, 4>& color,
                       std::optional<TextureHandle> depth = {});
        [[nodiscard]] std::optional<RhiError>
        BeginRendering(const AcquiredImage& image, const std::array<float, 4>& color,
                       std::optional<TextureHandle> depth = {});
        [[nodiscard]] std::optional<RhiError>
        BeginRendering(TextureAttachment target, const std::array<float, 4>& color,
                       std::optional<TextureAttachment> depth = {});
        // The caller synchronizes color Load as ColorAttachmentReadWrite and supplies defined
        // contents. Clear and Discard begin with ColorAttachmentWrite. Blending within the interval
        // can read the color produced by Clear or preserved by Load. Discard leaves contents
        // undefined at the respective load or store boundary.
        [[nodiscard]] std::optional<RhiError> BeginRendering(const RenderingDesc& desc);
        [[nodiscard]] std::optional<RhiError> EndRendering();
        // Records a non-indexed triangle list within a rendering interval. Alpha blending
        // requires a color attachment initialized by Clear or Load.
        [[nodiscard]] std::optional<RhiError> Draw(GraphicsPipelineHandle pipeline,
                                                   const BindingArguments& bindings,
                                                   const DrawArguments& arguments);
        // Inside rendering, read exactly one MeshIndirectRecord at a 4-byte aligned offset
        // from a GPU-only IndirectArgument buffer. No count word is read. Synchronize it
        // as DrawIndirect / IndirectArgumentRead, separately from the shader bindings.
        [[nodiscard]] std::optional<RhiError>
        DrawMeshIndirect(MeshPipelineHandle pipeline, const BindingArguments& bindings,
                         const DrawMeshIndirectArguments& arguments);
        // Records compute work outside a rendering interval. Dependencies are explicit barriers.
        [[nodiscard]] std::optional<RhiError> Dispatch(ComputePipelineHandle pipeline,
                                                       const BindingArguments& bindings,
                                                       std::array<uint32_t, 3> groupCount);
        [[nodiscard]] std::optional<RhiError>
        CopyBuffer(BufferHandle source, BufferHandle destination, BufferCopyRegion region);
        [[nodiscard]] std::variant<ReadbackRecord, RhiError>
        CopyBufferToReadback(BufferHandle source, BufferHandle destination,
                             BufferCopyRegion region);
        // Copies one complete subresource. Handle-only copies select mip 0, layer 0.
        [[nodiscard]] std::optional<RhiError> CopyBufferToTexture(BufferHandle source,
                                                                  TextureHandle destination,
                                                                  BufferImageLayout layout);
        [[nodiscard]] std::variant<ReadbackRecord, RhiError>
        CopyTextureToBuffer(TextureHandle source, BufferHandle destination,
                            BufferImageLayout layout);
        [[nodiscard]] std::optional<RhiError> CopyBufferToTexture(BufferHandle source,
                                                                  TextureHandle destination,
                                                                  TextureSubresource subresource,
                                                                  BufferImageLayout layout);
        [[nodiscard]] std::variant<ReadbackRecord, RhiError>
        CopyTextureToBuffer(TextureHandle source, TextureSubresource subresource,
                            BufferHandle destination, BufferImageLayout layout);

    private:
        friend class Queue;
        explicit CommandList(Queue& queue) : m_Queue(&queue) {}
        [[nodiscard]] std::optional<RhiError> CheckRecording(const char* operation,
                                                             bool insideRendering) const;
        [[nodiscard]] detail::TextureSlot* ResolveTarget(TextureHandle texture,
                                                         const AcquiredImage* image) const;
        [[nodiscard]] std::optional<RhiError>
        RecordBarrier(TextureHandle texture, const AcquiredImage* image,
                      const TextureTransition& transition,
                      std::optional<TextureSubresourceRange> range = {});
        [[nodiscard]] std::optional<RhiError>
        RecordRendering(TextureAttachment target, const AcquiredImage* image,
                        const ColorAttachmentOps& color,
                        const std::optional<DepthAttachment>& depth);
        [[nodiscard]] std::variant<uint64_t, RhiError>
        RecordBufferCopy(BufferHandle source, BufferHandle destination, BufferCopyRegion region,
                         MemoryUsage destinationMemory, const char* operation);

        Queue* m_Queue;
    };
}
