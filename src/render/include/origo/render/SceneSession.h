#pragma once

#include <origo/render/GeometryWorkResult.h>
#include <origo/render/SceneShaderArtifacts.h>

#include <memory>
#include <span>

namespace origo::rhi
{
    class Device;
}

namespace origo::render
{
    namespace detail
    {
        struct SceneSessionTestAccess;
    }

    struct SceneSessionState
    {
        uint64_t sceneId;
        uint64_t acceptedRevision;
        std::optional<uint64_t> publishedRevision;
        uint64_t sequence;
    };

    using SceneProbeRequest = SceneSection;

    struct SceneMeshRequest
    {
        bool frustumCulling = true;
        // Omit for complete rendering. An explicit experiment may drop whole sections.
        std::optional<uint32_t> experimentalCapacity{};
    };

    struct SceneMeshReceipt
    {
        uint32_t capacity;
        bool frustumCulling;
        bool mayTruncate;
        // Recorded commands, including an indirect command whose GPU group count is zero.
        uint32_t indirectDraws;
    };

    struct SceneViewRequest
    {
        SceneViewDesc view;
        // Borrowed until SubmitView returns.
        std::span<const SceneProbeRequest> probes{};
        bool includeGraphDiagnostics = false;
        // Independent of direct draws, probes and graph diagnostics.
        std::optional<GeometryWorkRequest> geometryWork{};
        // One logical target. The device outlives the pool and every returned ticket.
        // The session does not keep the pool after submission.
        std::optional<WorkCaptureRequest> workCapture{};
        // Optional CPU evidence. No probe, readback or graph diagnostics required.
        std::optional<SceneSection> bindingInputs{};
        // The caller requested Statistics and only an optional observer needs Detailed.
        // A capture required for Detailed also implies this policy.
        bool allowStatisticsFallback = false;
        // Direct by default. Mesh and any independent observation share one compact list.
        std::optional<SceneMeshRequest> mesh{};
    };

    // Separate readback storage for the two versions of one in-place access.
    struct WorkCapturePair
    {
        rendergraph::CaptureReadback before;
        rendergraph::CaptureReadback after;
    };

    struct SceneViewReceipt
    {
        ScenePublishReceipt publication;
        SceneColor color;
        SceneRasterStats raster;
        GeometryWorkObservationStatus geometryWorkStatus = GeometryWorkObservationStatus::None;
        // A diagnostic belongs to the rejected plan. Read each ticket after the
        // publication point completes, or discard it when no longer needed.
        std::variant<std::monostate, rendergraph::CaptureReadback, WorkCapturePair,
                     rendergraph::CaptureDiagnostic>
            workCapture{};
        // Detailed itself was refused before recording. The submitted work uses Statistics.
        std::optional<WorkAdmission> rejectedUpgrade{};
        std::optional<SceneMeshReceipt> mesh{};
    };

    struct SceneProbeValue
    {
        GeometryId geometry;
        MaterialId material;
        uint32_t instanceFlags;
        glm::vec4 baseColor;
        glm::vec4 transformedPoint;

        [[nodiscard]] bool IsRasterEnabled() const;
    };

    struct SceneProbeResult
    {
        ScenePublishReceipt publication;
        SceneProbeRequest request;
        std::variant<SceneProbeValue, SceneSessionError> value;
    };

    struct SceneSettlement
    {
        bool cancellationPending = false;
        bool probesPending = false;
        bool geometryWorkPending = false;
        // The last submitted graphics point covers all earlier uses by the session.
        std::optional<rhi::SyncPoint> pendingPoint;
        std::optional<SceneSessionError> diagnostic;
    };

    struct ScenePollResult
    {
        SceneSettlement settlement;
        std::vector<SceneProbeResult> probes;
        std::vector<GeometryWorkResult> geometryWork;
    };

    enum class SceneCloseStatus
    {
        Pending,
        Closed,
        Faulted
    };

    struct SceneCloseResult
    {
        SceneCloseStatus status;
        SceneSettlement settlement;
        // A terminal error only permits destruction after fault settlement.
        bool canDestroy;
    };

    // The host serializes calls and scene edits on one thread. The Device and RenderScene
    // passed to Create must outlive the session. Destroy the session before moving or replacing
    // either borrowed object or calling Device::Shutdown.
    class SceneSession
    {
    public:
        // Supply a nonzero budget for raster sessions, including 32 bytes per geometry slot.
        // Metadata-only sessions need no geometry budget.
        // The budget must be a multiple of 16. Storage is allocated on the first enabled draw;
        // publishing metadata alone never allocates it or evicts live geometry.
        // The work observation budget is fixed at creation and does not enable generation.
        [[nodiscard]] static std::variant<std::unique_ptr<SceneSession>, SceneSessionError>
        Create(rhi::Device& device, RenderScene& scene, const SceneShaderArtifacts& shaders,
               uint64_t geometryStorageBytes = 0, GeometryWorkBudget workBudget = {});
        // Close must permit destruction after publication or while settlement is required.
        ~SceneSession();

        SceneSession(const SceneSession&) = delete;
        SceneSession& operator=(const SceneSession&) = delete;

        [[nodiscard]] SceneSessionState GetState() const;
        // Dry run against the loaded programs and current uncollected groups.
        // No reservation, collection or change to SubmitView's admission policy.
        [[nodiscard]] GeometryWorkAvailability
        InspectGeometryWork(const SceneViewDesc& view, GeometryWorkRequest request) const;
        // At most four probes per publication and two uncollected groups. A full probe budget
        // still allows publication, identified as BudgetFull in the receipt.
        // If creating a probe readback buffer fails, Publish returns an error before enqueueing the
        // publication and preserves accepted edits. The host may retry without probes after a
        // nonterminal error. After enqueueing succeeds, returning the receipt and taking ownership
        // of the probe readbacks require no further allocations.
        // A requested graph snapshot or its capture error is attached only to a successful
        // submission. Failure to capture diagnostics leaves the publication in place.
        [[nodiscard]] std::variant<ScenePublishReceipt, SceneSessionError>
        Publish(std::span<const SceneProbeRequest> probes = {},
                bool includeGraphDiagnostics = false, SceneExecution* execution = nullptr);
        [[nodiscard]] std::variant<SceneViewReceipt, SceneSessionError>
        SubmitView(const SceneViewRequest& request, SceneExecution* execution = nullptr);
        [[nodiscard]] std::variant<SceneCompositeResult, SceneSessionError>
        AddCompositePass(rendergraph::Graph& graph,
                         std::vector<rendergraph::ImportBinding>& imports,
                         std::vector<rendergraph::PassCallback>& callbacks, SceneColor& color,
                         const SceneOutputTarget& target);
        // Poll delivers completed observations once. If preparing the result storage fails,
        // Retry leaves both types of observation pending for a subsequent call.
        [[nodiscard]] ScenePollResult Poll();
        // Reserve both delivery queues before accepting reliable observations. Reuse the
        // buffer without moving its vectors. Nested arrays retry once, then fail per item.
        [[nodiscard]] ScenePollResult CreatePollBuffer() const;
        void PollInto(ScenePollResult& buffer);
        // Stops publication on the first call. Retry after polling and any host-side wait.
        // An expired host wait leaves ownership in place until canDestroy is returned.
        [[nodiscard]] SceneCloseResult Close();

    private:
        friend struct detail::SceneSessionTestAccess;
        void Collect(ScenePollResult& result, bool reliable);
        struct Impl;
        explicit SceneSession(std::unique_ptr<Impl> impl);

        std::unique_ptr<Impl> m_Impl;
    };
}
