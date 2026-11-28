#include "DrawTriangle.h"

#if ORIGO_SANDBOX_HAS_TRIANGLE
#include "ExecutableDirectory.h"

#include <ToolchainSample/DrawTriangle.h>
#include <origo/shader/ShaderContainer.h>

#include <fstream>
#include <iterator>
#endif

namespace origo::sandbox
{
#if ORIGO_SANDBOX_HAS_TRIANGLE
    std::variant<rhi::OwnedGraphicsPipeline, rhi::RhiError>
    CreateDrawTrianglePipeline(rhi::Device& device, rhi::TextureFormat colorFormat)
    {
        namespace ids = shader::ids::ToolchainSample::DrawTriangle;
        constexpr auto operation = "create DrawTriangle pipeline";
        const auto bindless = device.GetBindlessInfo();
        if (!bindless)
        {
            return rhi::RhiError{operation,
                                 "DrawTriangle requires a bindless device",
                                 {},
                                 rhi::RhiErrorKind::InvalidUsage};
        }
        std::error_code pathError;
        const auto directory = GetExecutableDirectory(pathError);
        if (pathError)
        {
            return rhi::RhiError{"locate sandbox executable", pathError.message(), {}};
        }
        const auto artifact = directory / "shaders" / "ToolchainSample" / "DrawTriangle.orsc";
        std::ifstream stream(artifact, std::ios::binary);
        if (!stream)
        {
            return rhi::RhiError{operation, "cannot open " + artifact.string(), {}};
        }
        const std::string bytes{std::istreambuf_iterator<char>{stream},
                                std::istreambuf_iterator<char>{}};
        const auto opened = shader::ShaderContainer::Open(std::as_bytes(std::span(bytes)));
        if (const auto* error = std::get_if<shader::ContainerError>(&opened))
        {
            return rhi::RhiError{
                operation, std::string(shader::DescribeContainerError(*error)), {}};
        }
        const auto& container = std::get<shader::ShaderContainer>(opened);
        const bool vulkan = bindless->strategy == rhi::BindlessStrategy::VulkanMutableV1;
        constexpr shader::ShaderIdentity identity{ids::kProgramId, ids::kLayoutSignature};
        const auto find = [&](shader::ShaderStage stage)
        {
            return container.FindEntry(identity, {vulkan ? shader::TargetProfile::VulkanSpirv16
                                                         : shader::TargetProfile::D3d12Sm66,
                                                  vulkan ? shader::BindingStrategy::VulkanMutableV1
                                                         : shader::BindingStrategy::D3d12DirectV1,
                                                  ids::kDefaultVariantId, stage});
        };
        const auto vertex = find(shader::ShaderStage::Vertex);
        const auto fragment = find(shader::ShaderStage::Fragment);
        for (const auto* entry : {&vertex, &fragment})
        {
            if (const auto* error = std::get_if<shader::ContainerError>(entry))
            {
                return rhi::RhiError{
                    operation, std::string(shader::DescribeContainerError(*error)), {}};
            }
        }
        const auto describe = [&](const shader::ShaderEntry& entry, rhi::ShaderStage stage,
                                  uint32_t pass, uint32_t push)
        {
            return rhi::PipelineShader{stage,
                                       vulkan ? rhi::ShaderProfile::VulkanSpirv16
                                              : rhi::ShaderProfile::D3d12Sm66,
                                       bindless->strategy,
                                       entry.entryPoint,
                                       entry.bytecode,
                                       pass,
                                       push};
        };
        return device.CreateGraphicsPipeline(
            {describe(std::get<shader::ShaderEntry>(vertex), rhi::ShaderStage::Vertex,
                      ids::kDefaultVertexPassSizeBytes, ids::kDefaultVertexPushSizeBytes),
             describe(std::get<shader::ShaderEntry>(fragment), rhi::ShaderStage::Fragment,
                      ids::kDefaultFragmentPassSizeBytes, ids::kDefaultFragmentPushSizeBytes),
             colorFormat});
    }
#else
    std::variant<rhi::OwnedGraphicsPipeline, rhi::RhiError>
    CreateDrawTrianglePipeline(rhi::Device&, rhi::TextureFormat)
    {
        return rhi::RhiError{"create DrawTriangle pipeline",
                             "this build has no DrawTriangle shader",
                             {},
                             rhi::RhiErrorKind::InvalidUsage};
    }
#endif
}
