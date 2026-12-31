#pragma once

#include "MeshWork.h"
#include "RenderSceneImpl.h"
#include "SceneObservations.h"
#include "SceneProbe.h"
#include "SceneRaster.h"

#include <origo/render/SceneGraphDiagnostics.h>
#include <origo/render/SceneSession.h>
#include <origo/render/SceneShaderArtifacts.h>
#include <origo/render/SceneSubmission.h>
#include <origo/rhi/Pipeline.h>

namespace origo::render::detail
{
    struct SceneGpuPrograms
    {
        std::array<rhi::OwnedComputePipeline, kSceneTables.size()> clear;
        std::array<rhi::OwnedComputePipeline, kSceneTables.size()> scatter;
        rhi::OwnedComputePipeline probe;
        rhi::OwnedComputePipeline clearGeometry;
        struct Detailed
        {
            rhi::OwnedComputePipeline clearFixed;
            rhi::OwnedComputePipeline buildFixed;
            rhi::OwnedComputePipeline clearChecks;
            rhi::OwnedComputePipeline consume;
        };
        struct Compact
        {
            rhi::OwnedComputePipeline clear;
            rhi::OwnedComputePipeline append;
            rhi::OwnedComputePipeline finalize;
            std::optional<Detailed> detailed;
        };
        std::optional<Compact> work;
        std::optional<MeshPrograms> mesh;

        [[nodiscard]] static std::variant<SceneGpuPrograms, rhi::RhiError>
        Create(rhi::Device& device, const SceneShaderArtifacts& artifacts);
    };

    // Work and rasterization always use one frozen view.
    struct SceneGpuView
    {
        SceneViewDesc desc;
        std::optional<GeometryWork> work{};
        std::optional<SceneSection> bindingInputs{};
    };

    // Borrowed only during graph construction. A cancelled batch never owns the ledger.
    struct WorkObservation
    {
        const GeometryWorkObservations& ledger;
        GeometryWorkObservations::Reservation reservation;
        std::optional<WorkCaptureRequest> capture;
        std::optional<GeometryWork> statistics;
        std::optional<rendergraph::CaptureDiagnostic> rejected;
        std::optional<WorkAdmission> rejectedUpgrade;
    };

    struct SceneSubmissionData
    {
        SceneReadbacks readbacks;
        std::optional<SceneError> observationDiagnostic;
        glm::mat4 worldToClip{1};
        std::vector<rendergraph::CaptureReadback> captures;
        SceneBindingResult bindingInputs{};
    };

    struct SceneSubmission
    {
        rhi::SyncPoint point;
        uint64_t revision;
        uint64_t sequence;
        SceneUpdateCounts uploads;
        uint64_t uploadBytes;
        size_t clearDispatches;
        size_t scatterDispatches;
        // The containers are constructed before enqueue and stay in place across receipt moves.
        std::unique_ptr<SceneSubmissionData> data;
        SceneGraphDiagnosticsResult graphDiagnostics;
        std::shared_ptr<SceneColorStorage> color{};
        SceneRasterStats raster{};
        std::optional<SceneMeshReceipt> mesh{};
    };

    template <typename T, typename... ExtraResults>
    using SceneGpuResult =
        std::variant<T, SceneError, SceneResidencyError, SceneDescriptorCapacityError,
                     SceneStorageError, GeometryWorkBudgetError, GeometryWorkError, rhi::RhiError,
                     rendergraph::GraphDiagnostic, rendergraph::CaptureDiagnostic, ExtraResults...>;

    using SceneGpuStatus = SceneGpuResult<std::monostate>;
    using SceneGpuSubmission =
        std::variant<SceneSubmission, rendergraph::SubmitNotEnqueued, SceneError, rhi::RhiError>;
    using SceneGpuPublishResult = SceneGpuResult<SceneSubmission, rendergraph::SubmitNotEnqueued>;

    struct SceneGpuTestAccess;

    struct SceneGpuLimits
    {
        uint32_t frameSlots = 2;
        uint32_t maxClearGroupsX = kSceneMaxDispatchGroupsX;
        SceneScatterLimits scatter{};
    };

    // Host-owned. The scene and device outlive their GPU scene state.
    class SceneGpu
    {
        struct FrameGraph
        {
            explicit FrameGraph(SceneGpu& gpu);
            std::optional<SceneGeometry::Transaction> geometry;
            std::optional<PreparedSceneView> view;
            std::optional<SceneRaster::Frame> raster;
            std::optional<SceneMeshReceipt> mesh;
            rendergraph::Graph graph;
            std::vector<rendergraph::ImportBinding> imports;
            SceneTableViews views;
            SceneTableVersions versions;
            ScenePasses passes;
            std::array<std::optional<rendergraph::AccessToken>, kSceneTables.size()> clears;
            SceneReadbackCopies copies;
            std::vector<rendergraph::BufferVersion> probeSources;
            std::optional<WorkCopySources> workSources;
            SceneUpdateCounts uploads{};
        };

    public:
        class Work
        {
        public:
            ~Work();
            Work(const Work&) = delete;
            Work& operator=(const Work&) = delete;

            // An unrecorded scene submission can rebuild against the latest table states while keeping its
            // frozen edits. A read is tied to the publication and snapshots selected at Build.
            [[nodiscard]] SceneGpuStatus Build(WorkObservation* observation = nullptr,
                                               SceneExecution* execution = nullptr);
            [[nodiscard]] SceneGpuStatus Record(WorkObservation* observation = nullptr,
                                                SceneExecution* execution = nullptr,
                                                bool captureShaderInputs = false);
            [[nodiscard]] SceneGpuSubmission Submit(bool includeGraphDiagnostics = false,
                                                    SceneExecution* execution = nullptr);
            [[nodiscard]] std::optional<rhi::RhiError> Cancel();
            [[nodiscard]] const rendergraph::SynchronizationPlan* GetSynchronization() const;

        private:
            friend class SceneGpu;
            friend struct SceneGpuTestAccess;

            enum class Phase
            {
                Unrecorded,
                Recorded,
                CancelOnly,
                Settled
            };

            Work(SceneGpu& gpu, std::span<const SceneProbeQuery> queries,
                 std::optional<SceneGpuView> view);
            [[nodiscard]] SceneGpuStatus Assemble(std::unique_ptr<FrameGraph>& graph,
                                                  bool rebuilding = false);
            [[nodiscard]] SceneGpuStatus Compile(std::unique_ptr<FrameGraph> graph,
                                                 WorkObservation* observation = nullptr,
                                                 SceneExecution* execution = nullptr);
            [[nodiscard]] SceneGpuStatus
            Record(rendergraph::CapturePool* pool,
                   std::span<const rendergraph::CaptureRequest> captures,
                   WorkObservation* observation = nullptr, SceneExecution* execution = nullptr,
                   bool captureShaderInputs = false);
            [[nodiscard]] std::optional<rhi::RhiError> CancelBatch();
            void SettleWithoutPoint(SceneSubmitStatus status);
            void ReleaseSettled() noexcept;
            [[nodiscard]] bool SelectsCurrentPublication() const;
            void FreezeBinding(SceneSection target) noexcept;

            SceneGpu& m_Gpu;
            std::vector<SceneProbeQuery> m_Queries;
            std::optional<RenderScene::Impl::SceneCandidate> m_Candidate;
            std::optional<SceneReadToken> m_Read;
            std::optional<SceneGpuView> m_View;
            std::shared_ptr<SceneBindingInputs> m_Binding;
            std::optional<SceneErrorKind> m_BindingError;
            uint64_t m_Revision = 0;
            uint64_t m_Sequence = 0;
            std::optional<PreparedSceneFrame> m_Frame;
            std::unique_ptr<FrameGraph> m_Graph;
            std::optional<rendergraph::ExecutionPlan> m_Plan;
            std::optional<rendergraph::ExecutionBatch> m_Batch;
            std::list<std::optional<rhi::SyncPoint>> m_Point{1};
            Phase m_Phase = Phase::Unrecorded;
        };

        [[nodiscard]] static SceneGpuResult<std::unique_ptr<SceneGpu>>
        Create(RenderScene& scene, rhi::Device& device, const SceneShaderArtifacts& artifacts,
               uint64_t geometryStorageBytes = 0, SceneGpuLimits limits = {});
        ~SceneGpu();

        SceneGpu(const SceneGpu&) = delete;
        SceneGpu& operator=(const SceneGpu&) = delete;

        [[nodiscard]] SceneGpuResult<std::unique_ptr<Work>>
        PrepareSceneSubmission(std::span<const SceneProbeQuery> queries,
                               std::optional<SceneGpuView> view = {},
                               SceneExecution* execution = nullptr);
        [[nodiscard]] SceneGpuResult<std::unique_ptr<Work>>
        PrepareRead(std::span<const SceneProbeQuery> queries);
        [[nodiscard]] SceneGpuStatus CollectCompleted();
        [[nodiscard]] std::optional<SceneError> Close();
        [[nodiscard]] std::optional<rhi::RhiError> AdvancePublishCancellation();
        [[nodiscard]] bool HasPendingPublishCancellation() const;
        [[nodiscard]] std::optional<rhi::SyncPoint> GetPendingCompletion() const;
        [[nodiscard]] uint64_t GetCompletedValue() const { return m_Completed; }
        [[nodiscard]] SceneRaster* GetRaster() const { return m_Raster.get(); }
        [[nodiscard]] bool HasMeshPrograms() const { return m_Programs.mesh.has_value(); }
        [[nodiscard]] std::optional<CompactGeometryWork> GetCompactWork() const;
        [[nodiscard]] GeometryWorkPrograms GetWorkPrograms(GeometryWorkInspection inspection) const;
        void QuarantinePublication() { m_Scene.QuarantinePublication(); }

        // Convenience for a scene submission recorded and submitted in one call. A definite rejection is
        // returned after cancelling the batch. Explicit Work retains the batch for retry.
        [[nodiscard]] SceneGpuPublishResult Publish(std::span<const SceneProbeQuery> queries,
                                                    bool includeGraphDiagnostics = false,
                                                    std::optional<SceneGpuView> view = {},
                                                    WorkObservation* observation = nullptr,
                                                    SceneExecution* execution = nullptr);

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

        SceneGpu(RenderScene::Impl& scene, rhi::Device& device, SceneGpuPrograms programs,
                 std::unique_ptr<SceneFrameStorage> frames, Tables tables);

        [[nodiscard]] static SceneGpuResult<std::unique_ptr<SceneGpu>>
        Create(RenderScene& scene, rhi::Device& device, const SceneShaderArtifacts& artifacts,
               rhi::BufferUsage tableUsage, uint64_t geometryStorageBytes = 0,
               SceneGpuLimits limits = {});
        [[nodiscard]] SceneTableVersions
        ImportTables(rendergraph::Graph& graph, std::vector<rendergraph::ImportBinding>& imports);
        void AddClears(FrameGraph& frameGraph);
        [[nodiscard]] SceneUpdateCounts AddScatter(FrameGraph& frameGraph,
                                                   const PreparedSceneFrame& frame);
        [[nodiscard]] std::optional<rhi::RhiError> CancelPublishWork(std::unique_ptr<Work> work);

        RenderScene::Impl& m_Scene;
        rhi::Device& m_Device;
        SceneGpuPrograms m_Programs;
        std::unique_ptr<SceneFrameStorage> m_Frames;
        Tables m_Tables;
        std::unique_ptr<rendergraph::TransientPool> m_Transients;
        std::unique_ptr<SceneRaster> m_Raster;
        std::unique_ptr<SceneGeometry> m_Geometry;
        std::list<std::optional<rhi::SyncPoint>> m_Points;
        uint64_t m_Completed = 0;
        size_t m_Outstanding = 0;
        Work* m_Active = nullptr;
        std::unique_ptr<Work> m_PendingPublishCancellation;
        bool m_Initialized = false;
        bool m_Closed = false;
    };
}
