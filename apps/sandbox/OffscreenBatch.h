#pragma once

#include <origo/rendergraph/Execution.h>

namespace origo::sandbox
{
    [[nodiscard]] std::variant<rhi::SyncPoint, rhi::RhiError>
    SubmitOffscreenBatch(rendergraph::ExecutionBatch& batch,
                         std::vector<rendergraph::RecordedReadback>& readbacks,
                         std::vector<rendergraph::CaptureReadback>& captures,
                         rendergraph::ExecutionObservation* observation = nullptr);
    [[nodiscard]] std::variant<rhi::SyncPoint, rhi::RhiError>
    SubmitOffscreenBatch(rendergraph::ExecutionBatch& batch,
                         rendergraph::ExecutionObservation* observation = nullptr);

    [[nodiscard]] std::optional<rhi::RhiError>
    TryCancelOffscreenBatch(rendergraph::ExecutionBatch& batch);
}
