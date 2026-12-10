#include "SandboxShader.h"

#include "ExecutableDirectory.h"

#include <fstream>
#include <iterator>

namespace origo::sandbox
{
#if ORIGO_SANDBOX_HAS_TRIANGLE
    std::variant<std::shared_ptr<const std::string>, rhi::RhiError>
    LoadShaderBytes(const std::filesystem::path& artifact)
    {
        std::error_code error;
        const auto directory = GetExecutableDirectory(error);
        if (error)
        {
            return rhi::RhiError{"locate sandbox executable", error.message(), {}};
        }
        const auto path = directory / "shaders" / artifact;
        const auto operation = "load " + path.filename().string();
        std::ifstream stream(path, std::ios::binary);
        if (!stream)
        {
            return rhi::RhiError{operation, "cannot open " + path.string(), {}};
        }
        return std::make_shared<const std::string>(std::istreambuf_iterator<char>{stream},
                                                   std::istreambuf_iterator<char>{});
    }

    std::variant<GraphicsShader, rhi::RhiError> LoadGraphicsShader(const ShaderProgram& program,
                                                                   rhi::BindlessStrategy binding)
    {
        auto loaded = LoadShaderBytes(program.artifact);
        if (const auto* error = std::get_if<rhi::RhiError>(&loaded))
        {
            return *error;
        }
        auto bytes = std::get<std::shared_ptr<const std::string>>(std::move(loaded));
        const auto operation = "load " + program.artifact.filename().string();
        const auto opened = shader::ShaderContainer::Open(std::as_bytes(std::span(*bytes)));
        if (const auto* failure = std::get_if<shader::ContainerError>(&opened))
        {
            return rhi::RhiError{
                operation, std::string(shader::DescribeContainerError(*failure)), {}};
        }
        const bool vulkan = binding == rhi::BindlessStrategy::VulkanMutableV1;
        const auto& container = std::get<shader::ShaderContainer>(opened);
        GraphicsShader result{std::move(bytes)};
        for (const bool vertex : {true, false})
        {
            const auto found = container.FindEntry(
                program.identity,
                {vulkan ? shader::TargetProfile::VulkanSpirv16 : shader::TargetProfile::D3d12Sm66,
                 vulkan ? shader::BindingStrategy::VulkanMutableV1
                        : shader::BindingStrategy::D3d12DirectV1,
                 program.variant,
                 vertex ? shader::ShaderStage::Vertex : shader::ShaderStage::Fragment});
            if (const auto* failure = std::get_if<shader::ContainerError>(&found))
            {
                return rhi::RhiError{operation,
                                     std::string(vulkan ? "spirv_1_6" : "sm_6_6") +
                                         (vertex ? " vertex: " : " fragment: ") +
                                         std::string(shader::DescribeContainerError(*failure)),
                                     {}};
            }
            const auto& entry = std::get<shader::ShaderEntry>(found);
            (vertex ? result.vertex : result.fragment) = {
                vertex ? rhi::ShaderStage::Vertex : rhi::ShaderStage::Fragment,
                vulkan ? rhi::ShaderProfile::VulkanSpirv16 : rhi::ShaderProfile::D3d12Sm66,
                binding,
                entry.entryPoint,
                entry.bytecode,
                vertex ? program.vertexPass : program.fragmentPass,
                vertex ? program.vertexPush : program.fragmentPush};
        }
        return result;
    }

#endif
    std::variant<rhi::OwnedGraphicsPipeline, rhi::RhiError>
    GraphicsShader::Create(rhi::Device& device, rhi::TextureFormat format,
                           rhi::ColorBlendMode blend) const
    {
        return device.CreateGraphicsPipeline(
            {.vertex = vertex, .fragment = fragment, .colorFormat = format, .colorBlend = blend});
    }
}
