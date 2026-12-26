#pragma once

#include <origo/render/GeometryWorkTypes.h>
#include <origo/render/RenderScene.h>
#include <origo/render/SceneGraphDiagnostics.h>
#include <origo/render/SceneTable.h>
#include <origo/render/SceneView.h>
#include <origo/rendergraph/Capture.h>
#include <origo/rendergraph/GpuTimings.h>
#include <origo/rhi/Queue.h>

#include <functional>
#include <memory>
#include <variant>

namespace origo::render
{
    enum class SceneSessionErrorKind
    {
        Retry,
        CancellationPending,
        InvalidWork,
        Terminal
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

    enum class SceneProbeStatus
    {
        None,
        Submitted,
        BudgetFull
    };

    // The pass resolves these names to this graph's access and full header range.
    enum class WorkCaptureTarget
    {
        CountsBeforeFinalize,
        BucketAfterFinalize,
        // A single request for both sides of the same update. Requires two slots.
        CountsAroundAppend
    };

    struct WorkCaptureRequest
    {
        WorkCaptureTarget target;
        std::reference_wrapper<rendergraph::CapturePool> pool;
        // Only set for a conditional Statistics -> Detailed upgrade. Independent
        // readers of Detailed keep their work even when the copy cannot be reserved.
        bool requireForDetailed = false;
    };

    // Synchronous observation only. Neither a candidate nor an in-flight result borrows this.
    struct SceneExecution
    {
        rendergraph::ExecutionObservation graph;
        profiling::ScopeId freeze{};
        profiling::ScopeId build{};
        profiling::ScopeId compile{};
        rendergraph::TimingRequest* timing = nullptr;
    };

    using SceneBindingResult =
        std::variant<std::monostate, std::shared_ptr<const SceneBindingInputs>, SceneErrorKind>;

    struct ScenePublishReceipt
    {
        uint64_t sceneId;
        uint64_t revision;
        uint64_t sequence;
        rhi::SyncPoint point;
        SceneUpdateCounts uploadCounts;
        uint64_t uploadBytes;
        SceneProbeStatus probeStatus;
        SceneGraphDiagnosticsResult graphDiagnostics{};
        // A batch-level observation failure does not revoke the publication or matched results.
        std::optional<SceneError> observationDiagnostic{};
        // Empty when not requested. A failed sample leaves the publication intact.
        SceneBindingResult bindingInputs{};
    };
}
