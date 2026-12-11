#include "SandboxShader.h"

#include <origo/core/BinaryFile.h>
#include <origo/platform/ExecutableDirectory.h>

#include <utility>

namespace origo::sandbox
{
#if ORIGO_SANDBOX_HAS_TRIANGLE
    std::variant<std::shared_ptr<const std::vector<std::byte>>, rhi::RhiError>
    LoadShaderBytes(const std::filesystem::path& artifact)
    {
        const auto directory = platform::GetExecutableDirectory();
        if (const auto* error = std::get_if<std::error_code>(&directory))
        {
            return rhi::RhiError{"locate sandbox executable", error->message(), {}};
        }
        const auto path = std::get<std::filesystem::path>(directory) / "shaders" / artifact;
        const auto operation = "load " + path.filename().string();
        auto loaded = core::ReadBinaryFile(path);
        if (const auto* failure = std::get_if<core::BinaryFileError>(&loaded))
        {
            const char* message =
                *failure == core::BinaryFileError::Open ? "cannot open " : "cannot read ";
            return rhi::RhiError{operation, message + path.string(), {}};
        }
        return std::make_shared<const std::vector<std::byte>>(
            std::get<std::vector<std::byte>>(std::move(loaded)));
    }

    std::variant<GraphicsShader, rhi::RhiError> LoadGraphicsShader(const ShaderProgram& program,
                                                                   rhi::BindlessStrategy binding)
    {
        auto loaded = LoadShaderBytes(program.artifact);
        if (const auto* error = std::get_if<rhi::RhiError>(&loaded))
        {
            return *error;
        }
        GraphicsShader result{
            std::get<std::shared_ptr<const std::vector<std::byte>>>(std::move(loaded))};
        const auto operation = "load " + program.artifact.filename().string();
        const auto opened = shader::ShaderContainer::Open(*result.bytes);
        if (const auto* failure = std::get_if<shader::ContainerError>(&opened))
        {
            return rhi::RhiError{
                operation, std::string(shader::DescribeContainerError(*failure)), {}};
        }
        const bool vulkan = binding == rhi::BindlessStrategy::VulkanMutableV1;
        const auto& container = std::get<shader::ShaderContainer>(opened);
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
