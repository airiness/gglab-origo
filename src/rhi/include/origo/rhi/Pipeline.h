#pragma once

#include <origo/rhi/Bindless.h>
#include <origo/rhi/Texture.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace origo::rhi
{
    enum class ShaderStage
    {
        Vertex,
        Fragment,
        Compute,
        Mesh
    };

    enum class ShaderProfile
    {
        VulkanSpirv16,
        D3d12Sm66
    };

    enum class CullMode
    {
        None,
        Back
    };

    // The caller keeps the entry point and bytecode alive until pipeline creation returns.
    struct PipelineShader
    {
        ShaderStage stage;
        ShaderProfile profile;
        BindlessStrategy binding;
        std::string_view entryPoint;
        std::span<const std::byte> bytecode;
        uint32_t passSizeBytes = 0;
        uint32_t pushSizeBytes = 0;
    };

    enum class ColorBlendMode
    {
        Opaque,
        // Straight-alpha source-over. RGB uses SrcAlpha / OneMinusSrcAlpha,
        // and alpha uses One / OneMinusSrcAlpha.
        Alpha
    };

    struct GraphicsPipelineDesc
    {
        PipelineShader vertex;
        PipelineShader fragment;
        TextureFormat colorFormat = TextureFormat::Rgba8Unorm;
        CullMode cullMode = CullMode::None;
        // D32Float enables depth writes and a strict Greater comparison.
        std::optional<TextureFormat> depthFormat;
        ColorBlendMode colorBlend = ColorBlendMode::Opaque;
    };

    // Supply the local size and declared output bounds from the selected mesh entry.
    // RHI checks the supplied metadata against device limits. It does not reflect bytecode
    // or infer output storage and shared memory use from the output counts.
    struct MeshPipelineDesc
    {
        PipelineShader mesh;
        PipelineShader fragment;
        std::array<uint32_t, 3> threadGroupSize{};
        uint32_t maxOutputVertices = 0;
        uint32_t maxOutputPrimitives = 0;
        TextureFormat colorFormat = TextureFormat::Rgba8Unorm;
        CullMode cullMode = CullMode::None;
        std::optional<TextureFormat> depthFormat;
        ColorBlendMode colorBlend = ColorBlendMode::Opaque;
    };

    struct ComputePipelineDesc
    {
        PipelineShader compute;
        std::array<uint32_t, 3> threadGroupSize;
    };

    template <typename Handle> class OwnedPipeline
    {
    public:
        OwnedPipeline() = default;
        OwnedPipeline(OwnedPipeline&& other) noexcept;
        OwnedPipeline& operator=(OwnedPipeline&& other) noexcept;
        ~OwnedPipeline();
        [[nodiscard]] Handle GetHandle() const { return m_Handle; }
        void Reset() noexcept;

    private:
        friend class Device;
        OwnedPipeline(detail::DeviceResources& resources, Handle handle);
        detail::DeviceResources* m_Resources = nullptr;
        Handle m_Handle;
    };

    using OwnedGraphicsPipeline = OwnedPipeline<GraphicsPipelineHandle>;
    using OwnedMeshPipeline = OwnedPipeline<MeshPipelineHandle>;
    using OwnedComputePipeline = OwnedPipeline<ComputePipelineHandle>;
}
