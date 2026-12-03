#include "DrawTriangle.h"

#if ORIGO_SANDBOX_HAS_TRIANGLE
#include <ToolchainSample/DrawTriangle.h>
#endif

namespace origo::sandbox
{
    std::optional<rhi::RhiError> CheckCaseBindings(std::string_view name,
                                                   rhi::BindlessDesc required,
                                                   rhi::BindlessDesc supported,
                                                   const std::optional<rhi::BindlessInfo>& enabled)
    {
        const auto operation = "check " + std::string(name) + " bindless requirements";
        if (supported.resourceCapacity < required.resourceCapacity ||
            supported.samplerCapacity < required.samplerCapacity)
        {
            return rhi::RhiError{
                operation, "adapter does not support the required bindless capacities", {}};
        }
        if (!enabled || enabled->resourceCapacity < required.resourceCapacity ||
            enabled->samplerCapacity < required.samplerCapacity)
        {
            return rhi::RhiError{
                operation, "required bindless capacities were not enabled for this session", {}};
        }
        return {};
    }

#if ORIGO_SANDBOX_HAS_TRIANGLE
    std::variant<GraphicsShader, rhi::RhiError> LoadDrawTriangle(rhi::Device& device,
                                                                 rhi::BindlessDesc supported)
    {
        namespace ids = shader::ids::ToolchainSample::DrawTriangle;
        const auto enabled = device.GetBindlessInfo();
        if (auto error =
                CheckCaseBindings("DrawTriangle", kDrawTriangleBindings, supported, enabled))
        {
            return *error;
        }
        return LoadGraphicsShader({"ToolchainSample/DrawTriangle.orsc",
                                   {ids::kProgramId, ids::kLayoutSignature},
                                   ids::kDefaultVariantId,
                                   ids::kDefaultVertexPassSizeBytes,
                                   ids::kDefaultVertexPushSizeBytes,
                                   ids::kDefaultFragmentPassSizeBytes,
                                   ids::kDefaultFragmentPushSizeBytes},
                                  enabled->strategy);
    }

#else
    std::variant<GraphicsShader, rhi::RhiError> LoadDrawTriangle(rhi::Device&, rhi::BindlessDesc)
    {
        return rhi::RhiError{"load DrawTriangle.orsc",
                             "this build has no DrawTriangle shader",
                             {},
                             rhi::RhiErrorKind::InvalidUsage};
    }
#endif
    std::variant<rhi::OwnedGraphicsPipeline, rhi::RhiError>
    CreateDrawTrianglePipeline(rhi::Device& device, rhi::TextureFormat format)
    {
        auto shader = LoadDrawTriangle(device, kDrawTriangleBindings);
        if (const auto* error = std::get_if<rhi::RhiError>(&shader))
        {
            return *error;
        }
        return std::get<GraphicsShader>(shader).Create(device, format);
    }
}
