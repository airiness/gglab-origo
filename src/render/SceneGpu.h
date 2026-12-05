#pragma once

#include "RenderSceneImpl.h"
#include "SceneFrameStorage.h"

#include <origo/rhi/Pipeline.h>

namespace origo::render::detail
{
    struct SceneShaderArtifacts
    {
        std::span<const std::byte> clear;
        std::span<const std::byte> scatter;
        std::span<const std::byte> probe;
    };

    struct SceneGpuPrograms
    {
        std::array<rhi::OwnedComputePipeline, kSceneTables.size()> clear;
        std::array<rhi::OwnedComputePipeline, kSceneTables.size()> scatter;
        rhi::OwnedComputePipeline probe;

        [[nodiscard]] static std::variant<SceneGpuPrograms, rhi::RhiError>
        Create(rhi::Device& device, const SceneShaderArtifacts& artifacts);
    };

    struct SceneProbeQuery
    {
        uint32_t instanceSlot;
        uint32_t sectionIndex;
    };

    struct SceneV1
    {
        rhi::SyncPoint point;
        uint64_t revision;
        uint64_t sequence;
        SceneUpdateCounts uploads;
        uint64_t uploadBytes;
        size_t clearDispatches;
        size_t scatterDispatches;
        std::vector<rhi::OwnedBuffer> readbackBuffers;
        std::vector<rendergraph::RecordedReadback> readbacks;
        std::vector<rendergraph::CaptureReadback> clearedTables;
    };

    template <typename T>
    using SceneGpuResult =
        std::variant<T, SceneError, SceneStorageError, rhi::RhiError, rendergraph::GraphDiagnostic,
                     rendergraph::CaptureDiagnostic>;

    struct SceneGpuTestAccess;

    // Host-owned. The scene and device outlive their GPU scene state.
    class SceneGpu
    {
    public:
        [[nodiscard]] static SceneGpuResult<std::unique_ptr<SceneGpu>>
        Create(RenderScene& scene, rhi::Device& device, const SceneShaderArtifacts& artifacts);
        ~SceneGpu();

        SceneGpu(const SceneGpu&) = delete;
        SceneGpu& operator=(const SceneGpu&) = delete;

        // The host can read the returned buffers after their point completes. A new publication
        // uses the same tables and starts once the preceding publication has completed.
        [[nodiscard]] SceneGpuResult<SceneV1> Publish(std::span<const SceneProbeQuery> queries);

    private:
        friend struct SceneGpuTestAccess;

        struct Table
        {
            Table(rhi::BufferDesc desc, rhi::OwnedBuffer buffer,
                  rendergraph::ImportedStructuredView srv);
            rhi::BufferDesc desc;
            rhi::OwnedBuffer buffer;
            rendergraph::ImportedResource imported;
            rendergraph::ImportedStructuredView srv;
        };

        using Tables = std::array<std::unique_ptr<Table>, kSceneTables.size()>;
        using TableVersions = std::array<rendergraph::BufferVersion, kSceneTables.size()>;
        struct FrameGraph;

        SceneGpu(RenderScene::Impl& scene, rhi::Device& device, SceneGpuPrograms programs,
                 std::unique_ptr<SceneFrameStorage> frames, Tables tables);

        [[nodiscard]] static SceneGpuResult<std::unique_ptr<SceneGpu>>
        Create(RenderScene& scene, rhi::Device& device, const SceneShaderArtifacts& artifacts,
               rhi::BufferUsage tableUsage);
        [[nodiscard]] TableVersions ImportTables(rendergraph::Graph& graph,
                                                 std::vector<rendergraph::ImportBinding>& imports);
        void AddClears(FrameGraph& frameGraph, TableVersions& versions, bool capture);
        [[nodiscard]] SceneUpdateCounts AddScatter(FrameGraph& frameGraph, TableVersions& versions,
                                                   const PreparedSceneFrame& frame);
        [[nodiscard]] std::optional<rhi::RhiError>
        AddProbes(FrameGraph& frameGraph, const TableVersions& versions,
                  const SceneRootBinding& root, std::span<const SceneProbeQuery> queries);
        [[nodiscard]] SceneGpuResult<SceneV1> Publish(std::span<const SceneProbeQuery> queries,
                                                      rendergraph::CapturePool* clearCapture);

        RenderScene::Impl& m_Scene;
        rhi::Device& m_Device;
        SceneGpuPrograms m_Programs;
        std::unique_ptr<SceneFrameStorage> m_Frames;
        Tables m_Tables;
        rendergraph::TransientPool m_Transients;
        bool m_Initialized = false;
        std::optional<rhi::SyncPoint> m_LastPublication;
    };
}
