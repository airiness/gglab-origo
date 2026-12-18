#pragma once

#include <origo/render/GeometryWorkTypes.h>
#include <origo/render/RenderScene.h>
#include <origo/render/SceneGraphDiagnostics.h>
#include <origo/render/SceneView.h>
#include <origo/rendergraph/Capture.h>
#include <origo/rendergraph/ExecutionObservation.h>
#include <origo/rhi/Queue.h>

#include <array>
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

    // Synchronous observation only. Neither a candidate nor an in-flight result borrows this.
    struct SceneExecution
    {
        rendergraph::ExecutionObservation graph;
        profiling::ScopeId freeze{};
        profiling::ScopeId build{};
        profiling::ScopeId compile{};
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
}
