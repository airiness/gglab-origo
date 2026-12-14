#include "PreparedSceneView.h"

#include <origo/core/CheckedArithmetic.h>
#include <origo/rhi/Device.h>

#include <glm/geometric.hpp>

#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>

namespace origo::render::detail
{
    namespace rg = rendergraph;

    namespace
    {
        std::optional<SceneError> EncodeLight(SceneAbi::SceneViewConstants& constants,
                                              const SceneDirectionalLight& light)
        {
            if (!math::IsFinite(light.towardLight) || light.towardLight == glm::vec3(0))
            {
                return SceneError{SceneErrorKind::InvalidScene, "prepare view", "lightDirection"};
            }
            if (!std::isfinite(light.ambient) || !std::isfinite(light.intensity) ||
                light.ambient < 0 || light.intensity < 0 ||
                static_cast<double>(light.ambient) + light.intensity >
                    std::numeric_limits<float>::max())
            {
                return SceneError{SceneErrorKind::InvalidScene, "prepare view", "lightIntensity"};
            }
            const glm::vec3 direction(glm::normalize(glm::dvec3(light.towardLight)));
            constants.lightDirectionIntensity = {
                {direction.x, direction.y, direction.z, light.intensity}};
            constants.ambientLight = light.ambient;
            constants.lightEnabled = 1;
            return {};
        }
    }

    std::variant<std::monostate, SceneError, rhi::RhiError> PreparedSceneView::Prepare(
        rhi::Device& device, rg::Graph& graph, std::vector<rg::ImportBinding>& imports,
        const SceneTableViews& views, const SceneTableAllocations& tables, uint64_t revision,
        uint64_t sequence, uint32_t geometryStorageBytes, bool hasReaders)
    {
        const auto& view = m_View;
        auto& constants = m_Constants;
        const auto extent = view.extent;
        if (extent.width == 0 || extent.height == 0 || !math::IsFinite(view.worldToView) ||
            !math::IsFinite(view.clearColor) || !(view.verticalFovRadians > 0.0f) ||
            !(view.verticalFovRadians < std::numbers::pi_v<float>) ||
            !std::isfinite(view.nearPlaneMeters) || view.nearPlaneMeters <= 0)
        {
            return SceneError{SceneErrorKind::InvalidScene, "prepare view", "view"};
        }
        const auto worldToClip =
            math::PerspectiveReverseZInfinite(view.verticalFovRadians,
                                              static_cast<float>(extent.width) /
                                                  static_cast<float>(extent.height),
                                              view.nearPlaneMeters) *
            view.worldToView;
        if (!math::IsFinite(worldToClip))
        {
            return SceneError{SceneErrorKind::InvalidScene, "prepare view", "projection"};
        }
        m_WorldToClip = worldToClip;
        constants.worldToClip = EncodeMatrix(m_WorldToClip);
        if (view.directionalLight)
        {
            if (const auto error = EncodeLight(constants, *view.directionalLight))
            {
                return *error;
            }
        }
        if (!hasReaders)
        {
            return std::monostate{};
        }
        std::array<uint32_t, kSceneTables.size()> indices{};
        for (size_t i = 0; i < views.size(); ++i)
        {
            indices[i] = views[i].GetIndex().GetValue();
        }
        constants.geometryStorageBytes = geometryStorageBytes;
        constants.scene = EncodeSceneRoot(tables, indices, revision, sequence);
        const auto info = *device.GetBindlessInfo();
        const auto alignedSize =
            core::TryAlignUp(sizeof(constants), info.constantOffsetAlignmentBytes);
        if (!alignedSize || *alignedSize > info.maxConstantRangeBytes ||
            *alignedSize > device.GetMaxBufferSize())
        {
            return SceneError{SceneErrorKind::InvalidCapacity, "prepare view", "viewConstants"};
        }
        const auto sizeBytes = *alignedSize;
        rhi::BufferDesc desc{sizeBytes, rhi::MemoryUsage::Dynamic, rhi::BufferUsage::ConstantBuffer,
                             "Scene View"};
        auto created = device.CreateBuffer(desc);
        if (auto* error = std::get_if<rhi::RhiError>(&created))
        {
            return std::move(*error);
        }
        m_Buffer = std::get<rhi::OwnedBuffer>(std::move(created));
        auto& imported = m_Imported.emplace(m_Buffer.GetHandle());
        std::vector<std::byte> initial(static_cast<size_t>(sizeBytes));
        std::memcpy(initial.data(), &constants, sizeof(constants));
        if (auto error = imported.WriteBuffer(device, 0, initial))
        {
            return std::move(*error);
        }
        m_Root.emplace(SceneRootBinding({m_Buffer.GetHandle(), imported, sizeBytes}, views));
        m_Version = m_Root->Import(graph, imports, "Scene View");
        return std::monostate{};
    }

    SceneRootCommand PreparedSceneView::Read(rg::Graph& graph, rg::PassHandle pass,
                                             rhi::PipelineStage constantStages,
                                             rhi::PipelineStage tableStages) const
    {
        const auto constant = graph.Read(
            pass, *m_Version, {rg::Usage::ConstantBuffer, constantStages}, m_Root->GetSlice());
        const auto read = [&](size_t i)
        {
            return graph.Read(pass, m_Versions[i], {rg::Usage::ShaderResource, tableStages},
                              m_Root->m_Frozen->GetViews()[i].GetRange());
        };
        return m_Root->Bind(constant, {read(0), read(1), read(2), read(3)});
    }
}
