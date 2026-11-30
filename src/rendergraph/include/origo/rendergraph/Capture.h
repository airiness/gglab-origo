#pragma once

#include <origo/rendergraph/Graph.h>

namespace origo::rendergraph
{
    struct CaptureRequest
    {
        AccessToken access;
        PassBoundary position;
        ResourceRange range;
    };

    enum class CaptureErrorCode
    {
        InvalidAccess,
        InvalidRange,
        UndefinedContents,
        UnsupportedTarget,
        MissingCopySource,
        BudgetExceeded,
        UnsupportedSynchronization
    };

    struct CaptureDiagnostic
    {
        CaptureErrorCode code;
        size_t request;
        std::optional<PassIndex> pass;
        std::optional<VersionId> version;
        ResourceRange range;
    };

    struct PlannedCapture
    {
        PassIndex pass;
        PassBoundary position;
        VersionId version;
        ResourceRange range;
        std::vector<ContentSource> contents;
        // Indices into the original request list. These share one actual copy.
        std::vector<size_t> requests;
    };

    [[nodiscard]] std::variant<std::vector<PlannedCapture>, CaptureDiagnostic>
    PlanCaptures(const ExecutionPlan& plan, std::span<const CaptureRequest> requests);
}
