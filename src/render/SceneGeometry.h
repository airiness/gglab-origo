#pragma once

#include "GeometryResidency.h"
#include "ScenePasses.h"

#include <memory>
#include <variant>

namespace origo::render::detail
{
    // Export persistent buffers for the next submission, including a path switch without edits.
    [[nodiscard]] constexpr rhi::PipelineStage SceneReaders(bool mesh)
    {
        using Stage = rhi::PipelineStage;
        constexpr auto direct = Stage::VertexShader | Stage::ComputeShader;
        return mesh ? direct | Stage::MeshShader | Stage::FragmentShader : direct;
    }

    // Sections are borrowed from the accepted scene only while building this graph.
    struct GeometryReadRequest
    {
        GeometryId geometry;
        std::span<const GeometrySection> sections;
        SceneGeometryRecord record;
    };

    struct GeometryUploadStats
    {
        uint64_t blocks = 0;
        uint64_t streamBytes = 0;
        uint64_t sectionBytes = 0;
        uint64_t paddingBytes = 0;
        uint64_t directoryBytes = 0;
        uint64_t clearBytes = 0;
        uint64_t clearDispatches = 0;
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
        friend struct SceneGpuTestAccess;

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
            [[nodiscard]] const GeometryUploadStats& GetStats() const { return m_Stats; }

        private:
            SceneGeometry& m_Store;
            std::optional<GeometryResidency::Reservation> m_Reservation;
            std::unique_ptr<Buffer> m_Staging;
            std::optional<GeometrySource> m_Source;
            GeometryUploadStats m_Stats{};
        };

        SceneGeometry(rhi::Device& device, uint64_t sceneId, uint64_t queue,
                      GeometryStorageLayout layout, rhi::ComputePipelineHandle clear,
                      uint32_t maxClearGroupsX, bool mesh = false);
        [[nodiscard]] std::variant<std::monostate, SceneError, ResidencyError, rhi::RhiError>
        Prepare(Transaction& transaction, rendergraph::Graph& graph,
                std::vector<rendergraph::ImportBinding>& imports, ScenePasses& passes,
                std::span<const GeometryReadRequest> requests,
                std::span<const GeometryId> deletions);

        void Collect(SceneCompletionPoint point) noexcept;

    private:
        void AddClear(Transaction& transaction, rendergraph::Graph& graph, ScenePasses& passes,
                      rendergraph::BufferVersion& version, uint64_t chunkBytes);
        [[nodiscard]] std::optional<rhi::RhiError>
        AddUpload(Transaction& transaction, rendergraph::Graph& graph,
                  std::vector<rendergraph::ImportBinding>& imports, ScenePasses& passes,
                  rendergraph::BufferVersion& version,
                  std::span<const GeometryReadRequest> requests);

        rhi::Device& m_Device;
        GeometryStorageLayout m_Layout;
        GeometryResidency m_Residency;
        rhi::ComputePipelineHandle m_Clear;
        const uint32_t m_MaxGroups;
        const rhi::PipelineStage m_Readers;
        std::unique_ptr<Buffer> m_Buffer;
        bool m_Initialized = false;
    };
}
