#pragma once

#include "SceneFrameStorage.h"

#include <origo/render/SceneShaderArtifacts.h>
#include <origo/render/SceneView.h>
#include <origo/rhi/Pipeline.h>

#include <functional>
#include <list>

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
        GeometryId geometry;
        glm::mat4 objectToWorld;
        std::span<const GeometrySection> sections;
        std::reference_wrapper<const GeometryData> data;
    };

    class SceneRaster
    {
        struct Buffer
        {
            Buffer(rhi::BufferDesc description, rhi::OwnedBuffer buffer);
            rendergraph::BufferVersion Import(rendergraph::Graph& graph,
                                              std::vector<rendergraph::ImportBinding>& imports);

            rhi::BufferDesc desc;
            rhi::OwnedBuffer owner;
            rendergraph::ImportedResource imported;
        };

        struct Mesh
        {
            Mesh(GeometryId id, rhi::BufferDesc desc, rhi::OwnedBuffer owner);
            GeometryId id;
            Buffer buffer;
        };

        struct MeshSource
        {
            rendergraph::BufferVersion version;
            rhi::BufferRange range;
        };

    public:
        struct Frame
        {
            std::list<Mesh> pendingMeshes;
            std::list<Buffer> uploads;
            std::unique_ptr<Buffer> constants;
            std::optional<SceneRootBinding> root;
            std::shared_ptr<SceneColorStorage> color;
            SceneRasterStats stats{};
        };

        [[nodiscard]] static std::variant<std::unique_ptr<SceneRaster>, rhi::RhiError>
        Create(rhi::Device& device, const SceneShaderArtifacts& artifacts);

        [[nodiscard]] std::variant<std::monostate, SceneError, rhi::RhiError>
        AddPass(Frame& frame, rendergraph::Graph& graph,
                std::vector<rendergraph::ImportBinding>& imports,
                std::vector<rendergraph::PassCallback>& callbacks, const SceneViewDesc& view,
                std::span<const RasterInstance> instances, const SceneTableViews& views,
                const std::array<rendergraph::BufferVersion, kSceneTables.size()>& versions,
                const SceneTableAllocations& tables, uint64_t revision, uint64_t sequence);

        [[nodiscard]] std::variant<rendergraph::WriteResult<rendergraph::TextureRange>, SceneError>
        AddCompositePass(rendergraph::Graph& graph,
                         std::vector<rendergraph::ImportBinding>& imports,
                         std::vector<rendergraph::PassCallback>& callbacks, SceneColor& color,
                         const SceneOutputTarget& target);

        void Commit(Frame& frame) noexcept;
        void Retire(uint64_t completed, const std::function<bool(GeometryId)>& isLive);
        [[nodiscard]] std::optional<rhi::SyncPoint> GetLastColorUse() const;
        [[nodiscard]] bool HasColorLease() const;

    private:
        explicit SceneRaster(rhi::Device& device) : m_Device(device) {}

        [[nodiscard]] std::variant<std::shared_ptr<SceneColorStorage>, SceneError, rhi::RhiError>
        AcquireColor(rhi::Extent2D extent);
        [[nodiscard]] std::variant<MeshSource, rhi::RhiError>
        PrepareMesh(Frame& frame, rendergraph::Graph& graph,
                    std::vector<rendergraph::ImportBinding>& imports,
                    std::vector<rendergraph::PassCallback>& callbacks,
                    const RasterInstance& instance);

        rhi::Device& m_Device;
        rhi::OwnedGraphicsPipeline m_GeometryPipeline;
        std::array<rhi::OwnedGraphicsPipeline, 4> m_CompositePipelines;
        std::list<Mesh> m_Meshes;
        std::array<std::shared_ptr<SceneColorStorage>, 2> m_Colors;
    };
}
