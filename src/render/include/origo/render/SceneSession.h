#pragma once

#include <origo/render/RenderScene.h>
#include <origo/render/SceneGraphDiagnostics.h>
#include <origo/render/SceneShaderArtifacts.h>
#include <origo/render/SceneView.h>
#include <origo/rendergraph/Capture.h>
#include <origo/rhi/Queue.h>

#include <array>
#include <cstddef>
#include <vector>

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

    enum class SceneSessionErrorKind
    {
        Retry,
        CancellationPending,
        InvalidWork,
        Terminal
    };

    // Independent of scene probes. A completed group stays charged until Poll delivers it.
    struct GeometryWorkBudget
    {
        uint64_t maxOutstandingBytes = 0;
        size_t maxOutstandingGroups = 2;
    };

    struct GeometryWorkBudgetError
    {
        uint64_t requiredBytes;
        size_t requiredGroups;
        GeometryWorkBudget capacity;
    };

    struct SceneSessionError
    {
        SceneSessionErrorKind kind;
        std::variant<SceneError, rhi::RhiError, rendergraph::GraphDiagnostic,
                     rendergraph::CaptureDiagnostic, SceneResidencyError,
                     SceneDescriptorCapacityError, GeometryWorkBudgetError, GeometryWorkError>
            cause;
        std::optional<size_t> queryIndex{};
    };

    struct SceneProbeRequest
    {
        InstanceId instance;
        uint32_t sectionIndex;
    };

    enum class GeometryWorkInspection
    {
        Statistics,
        Detailed
    };

    struct GeometryWorkRequest
    {
        GeometryWorkInspection inspection = GeometryWorkInspection::Statistics;
        bool frustumCulling = true;
        // Defaults to materialMapCapacity. Zero still tests and counts every enabled instance.
        std::optional<uint32_t> capacity{};
    };

    struct SceneViewRequest
    {
        SceneViewDesc view;
        // Borrowed until SubmitView returns.
        std::span<const SceneProbeRequest> probes{};
        bool includeGraphDiagnostics = false;
        // Independent of direct draws, probes and graph diagnostics.
        std::optional<GeometryWorkRequest> geometryWork{};
    };

    enum class SceneProbeStatus
    {
        None,
        Submitted,
        BudgetFull
    };

    struct ScenePublishReceipt
    {
        uint64_t sceneId;
        uint64_t revision;
        uint64_t sequence;
        rhi::SyncPoint point;
        // Instance, geometry, material and material map entries, respectively.
        std::array<uint64_t, 4> uploadCounts;
        uint64_t uploadBytes;
        SceneProbeStatus probeStatus;
        SceneGraphDiagnosticsResult graphDiagnostics{};
        // A batch-level observation failure does not revoke the publication or matched results.
        std::optional<SceneError> observationDiagnostic{};
    };

    enum class GeometryWorkObservationStatus
    {
        None,
        Submitted,
        BudgetFull
    };

    struct SceneViewReceipt
    {
        ScenePublishReceipt publication;
        SceneColor color;
        SceneRasterStats raster;
        GeometryWorkObservationStatus geometryWorkStatus = GeometryWorkObservationStatus::None;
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

    struct GeometryWorkItem
    {
        uint32_t instanceSlot;
        uint32_t sectionIndex;
        uint32_t instanceGeneration;
        uint32_t geometryGeneration;

        bool operator==(const GeometryWorkItem&) const = default;
    };

    struct GeometryWorkStatistics
    {
        uint64_t observedSequence;
        uint32_t testedInstances;
        uint32_t passedInstances;
        uint32_t requestedCount;
        uint32_t invalidInputs;
        uint32_t effectiveCount;
        uint32_t droppedCount;
        uint32_t overflow;
        uint32_t numericFallbacks;
        uint32_t invalidWorkItems;
    };

    enum class GeometryWorkStatus : uint32_t
    {
        Unwritten,
        Success,
        DirectoryGeneration,
        InvalidAddress,
        DirectoryOverlap,
        PositionRange,
        SectionRange,
        InvalidInstance,
        InvalidGeometry,
        BlockRange,
        InvalidMaterial,
        IndexRange,
        NonFinitePosition
    };

    // Values read by the consumer, not a reconstruction from the current scene.
    struct GeometryWorkCheck
    {
        uint32_t instanceSlot;
        uint32_t instanceGeneration;
        uint32_t sectionIndex;
        uint32_t mapSlot;
        uint32_t geometrySlot;
        uint32_t geometryGeneration;
        uint32_t materialSlot;
        uint32_t materialGeneration;
        uint32_t firstTriangle;
        uint32_t triangleCount;
        uint32_t index0;
        uint32_t index1;
        uint32_t index2;
        GeometryWorkStatus status;
        glm::vec4 localPosition;
        glm::vec4 worldPosition;
    };

    struct GeometryWorkData
    {
        // Statistics returns only the counters. Detailed adds one fixed entry per map
        // and capacity entries in each paired array (both engaged even for zero capacity).
        std::optional<GeometryWorkStatistics> statistics;
        std::optional<std::vector<GeometryWorkItem>> fixed;
        // Only [0, effectiveCount) contains work. The remaining checks are Unwritten.
        std::optional<std::vector<GeometryWorkItem>> list;
        std::optional<std::vector<GeometryWorkCheck>> checks;
    };

    struct GeometryWorkResult
    {
        ScenePublishReceipt publication;
        SceneViewDesc view;
        glm::mat4 worldToClip;
        GeometryWorkRequest request;
        uint32_t materialMapCapacity;
        uint32_t capacity;
        std::variant<GeometryWorkData, SceneSessionError> value;
        // Complete, identity-checked evidence for a rejected Detailed observation only.
        // A failed map, missing copy or sequence mismatch never supplies partial arrays.
        std::optional<GeometryWorkData> rejected{};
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
                bool includeGraphDiagnostics = false);
        [[nodiscard]] std::variant<SceneViewReceipt, SceneSessionError>
        SubmitView(const SceneViewRequest& request);
        [[nodiscard]] std::variant<SceneCompositeResult, SceneSessionError>
        AddCompositePass(rendergraph::Graph& graph,
                         std::vector<rendergraph::ImportBinding>& imports,
                         std::vector<rendergraph::PassCallback>& callbacks, SceneColor& color,
                         const SceneOutputTarget& target);
        // Poll delivers completed observations once. If preparing the result storage fails,
        // Retry leaves both types of observation pending for a subsequent call.
        [[nodiscard]] ScenePollResult Poll();
        // Stops publication on the first call. Retry after polling and any host-side wait.
        // An expired host wait leaves ownership in place until canDestroy is returned.
        [[nodiscard]] SceneCloseResult Close();

    private:
        friend struct detail::SceneSessionTestAccess;
        struct Impl;
        explicit SceneSession(std::unique_ptr<Impl> impl);

        std::unique_ptr<Impl> m_Impl;
    };
}
