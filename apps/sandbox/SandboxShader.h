#pragma once

#include <origo/rhi/Device.h>
#if ORIGO_SANDBOX_HAS_TRIANGLE
#include <origo/shader/ShaderContainer.h>
#endif

#include <cstddef>
#include <filesystem>
#include <memory>
#include <vector>

namespace origo::sandbox
{
    struct GraphicsShader
    {
        // Stage names and bytecode refer into this immutable container.
        std::shared_ptr<const std::vector<std::byte>> bytes;
        rhi::PipelineShader vertex, fragment;

        std::variant<rhi::OwnedGraphicsPipeline, rhi::RhiError>
        Create(rhi::Device& device, rhi::TextureFormat format,
               rhi::ColorBlendMode blend = rhi::ColorBlendMode::Opaque) const;
    };

#if ORIGO_SANDBOX_HAS_TRIANGLE
    struct ShaderProgram
    {
        std::filesystem::path artifact;
        shader::ShaderIdentity identity;
        uint64_t variant;
        uint32_t vertexPass, vertexPush, fragmentPass, fragmentPush;
    };

    std::variant<std::shared_ptr<const std::vector<std::byte>>, rhi::RhiError>
    LoadShaderBytes(const std::filesystem::path& artifact);

    std::variant<GraphicsShader, rhi::RhiError> LoadGraphicsShader(const ShaderProgram& program,
                                                                   rhi::BindlessStrategy binding);
#endif
}
