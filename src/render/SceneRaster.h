#pragma once

#include "SceneFrameStorage.h"
#include "SceneGeometry.h"

#include <origo/render/SceneShaderArtifacts.h>
#include <origo/render/SceneView.h>
#include <origo/rhi/Pipeline.h>

namespace origo::render::detail
{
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
        struct ViewBuffer
        {
            explicit ViewBuffer(rhi::OwnedBuffer buffer);
            rhi::OwnedBuffer owner;
            rendergraph::ImportedResource imported;
        };

    public:
        struct Frame
        {
            std::optional<rendergraph::BufferVersion> viewConstants;
            std::unique_ptr<ViewBuffer> constants;
            std::optional<SceneRootBinding> root;
            std::shared_ptr<SceneColorStorage> color;
            SceneRasterStats stats{};
        };

        [[nodiscard]] static std::variant<std::unique_ptr<SceneRaster>, rhi::RhiError>
        Create(rhi::Device& device, const SceneShaderArtifacts& artifacts);

        [[nodiscard]] std::variant<std::monostate, SceneError, rhi::RhiError>
        AddPass(Frame& frame, rendergraph::Graph& graph,
                std::vector<rendergraph::ImportBinding>& imports, ScenePasses& passes,
                const SceneViewDesc& view, std::span<const RasterInstance> instances,
                const std::optional<GeometrySource>& geometry, const SceneTableViews& views,
                const std::array<rendergraph::BufferVersion, kSceneTables.size()>& versions,
                const SceneTableAllocations& tables, uint64_t revision, uint64_t sequence);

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
