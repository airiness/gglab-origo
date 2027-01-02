#pragma once

#include "PreparedSceneView.h"
#include "SceneGeometry.h"

#include <origo/render/SceneShaderArtifacts.h>
#include <origo/render/SceneView.h>
#include <origo/rhi/Pipeline.h>

namespace origo::render::detail
{
    struct MeshPrograms;
    struct MeshDrawBatch;

    struct SceneColorStorage
    {
        SceneColorStorage(rhi::TextureDesc desc, rhi::OwnedTexture texture);

        rhi::TextureDesc desc;
        rhi::OwnedTexture texture;
        rendergraph::ImportedResource imported;
    };

    struct RasterInstance
    {
        InstanceId id;
        glm::mat4 objectToWorld;
        std::span<const GeometrySection> sections;
        bool hasNormals;
    };

    class SceneRaster
    {
    public:
        struct Frame
        {
            std::shared_ptr<SceneColorStorage> color;
            SceneRasterStats stats{};
        };

        [[nodiscard]] static std::variant<std::unique_ptr<SceneRaster>, rhi::RhiError>
        Create(rhi::Device& device, const SceneShaderArtifacts& artifacts);

        [[nodiscard]] std::variant<std::monostate, SceneError, rhi::RhiError>
        AddPass(Frame& frame, rendergraph::Graph& graph,
                std::vector<rendergraph::ImportBinding>& imports, ScenePasses& passes,
                const PreparedSceneView& prepared, std::span<const RasterInstance> instances,
                const std::optional<GeometrySource>& geometry, uint64_t* sectionVisits,
                const MeshPrograms* mesh = nullptr, const MeshDrawBatch* batch = nullptr);

        [[nodiscard]] std::variant<SceneCompositeResult, SceneError>
        AddCompositePass(rendergraph::Graph& graph,
                         std::vector<rendergraph::ImportBinding>& imports,
                         std::vector<rendergraph::PassCallback>& callbacks, SceneColor& color,
                         const SceneOutputTarget& target);

        [[nodiscard]] std::optional<rhi::SyncPoint> GetLastColorUse() const;
        [[nodiscard]] bool HasColorLease() const;

    private:
        explicit SceneRaster(rhi::Device& device) : m_Device(device) {}

        [[nodiscard]] std::variant<std::shared_ptr<SceneColorStorage>, SceneError, rhi::RhiError>
        AcquireColor(rhi::Extent2D extent);

        rhi::Device& m_Device;
        rhi::OwnedGraphicsPipeline m_GeometryPipeline;
        std::array<rhi::OwnedGraphicsPipeline, 4> m_CompositePipelines;
        std::array<std::shared_ptr<SceneColorStorage>, 2> m_Colors;
    };
}
