#pragma once

#include "GeometryResidency.h"

#include <origo/render/SceneView.h>

#include <memory>
#include <variant>

namespace origo::render::detail
{
    // Sections are borrowed from the accepted scene only while building this graph.
    struct RasterInstance
    {
        InstanceId id;
        GeometryId geometry;
        glm::mat4 objectToWorld;
        std::span<const GeometrySection> sections;
        SceneGeometryRecord record;
    };

    struct GeometrySource
    {
        rendergraph::BufferVersion version;
        rhi::BufferRange range;
    };

    // One geometry store per graphics session. The graph owns the transaction until
    // successful enqueue or confirmed cancellation.
    class SceneGeometry
    {
        struct Buffer
        {
            Buffer(rhi::BufferDesc desc, rhi::OwnedBuffer owned);
            rendergraph::BufferVersion Import(rendergraph::Graph& graph,
                                              std::vector<rendergraph::ImportBinding>& imports);
            rhi::BufferDesc desc;
            rhi::OwnedBuffer owner;
            rendergraph::ImportedResource state;
        };

    public:
        class Transaction
        {
            friend class SceneGeometry;

        public:
            explicit Transaction(SceneGeometry& store) : m_Store(store) {}
            Transaction(const Transaction&) = delete;
            Transaction& operator=(const Transaction&) = delete;
            ~Transaction();

            void Commit(SceneCompletionPoint point) noexcept;
            [[nodiscard]] const std::optional<GeometrySource>& GetSource() const
            {
                return m_Source;
            }
            [[nodiscard]] const SceneRasterStats& GetStats() const { return m_Stats; }

        private:
            SceneGeometry& m_Store;
            std::optional<GeometryResidency::Reservation> m_Reservation;
            std::unique_ptr<Buffer> m_Staging;
            std::optional<GeometrySource> m_Source;
            SceneRasterStats m_Stats{};
        };

        SceneGeometry(rhi::Device& device, uint64_t sceneId, uint64_t queue,
                      GeometryStorageLayout layout, rhi::ComputePipelineHandle clear);
        [[nodiscard]] std::variant<std::monostate, SceneError, ResidencyError, rhi::RhiError>
        Prepare(Transaction& transaction, rendergraph::Graph& graph,
                std::vector<rendergraph::ImportBinding>& imports,
                std::vector<rendergraph::PassCallback>& callbacks,
                std::span<const RasterInstance> instances, std::span<const GeometryId> deletions,
                uint64_t otherDescriptors);

        void Collect(SceneCompletionPoint point) noexcept;

    private:
        friend struct SceneGpuTestAccess;
        void AddClear(Transaction& transaction, rendergraph::Graph& graph,
                      std::vector<rendergraph::PassCallback>& callbacks,
                      rendergraph::BufferVersion& version, uint64_t chunkBytes);
        [[nodiscard]] std::optional<rhi::RhiError>
        AddUpload(Transaction& transaction, rendergraph::Graph& graph,
                  std::vector<rendergraph::ImportBinding>& imports,
                  std::vector<rendergraph::PassCallback>& callbacks,
                  rendergraph::BufferVersion& version, std::span<const RasterInstance> instances);

        rhi::Device& m_Device;
        GeometryStorageLayout m_Layout;
        GeometryResidency m_Residency;
        rhi::ComputePipelineHandle m_Clear;
        uint32_t m_MaxGroups;
        std::unique_ptr<Buffer> m_Buffer;
        bool m_Initialized = false;
    };
}
