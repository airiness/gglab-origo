#pragma once

#include <origo/rendergraph/Execution.h>

namespace origo::sandbox
{
    [[nodiscard]] std::variant<rhi::SyncPoint, rhi::RhiError>
    SubmitOffscreenBatch(rendergraph::ExecutionBatch& batch,
                         std::vector<rendergraph::RecordedReadback>& readbacks,
                         std::vector<rendergraph::CaptureReadback>& captures);
    [[nodiscard]] std::variant<rhi::SyncPoint, rhi::RhiError>
    SubmitOffscreenBatch(rendergraph::ExecutionBatch& batch);

    [[nodiscard]] std::optional<rhi::RhiError>
    TryCancelOffscreenBatch(rendergraph::ExecutionBatch& batch);
}
