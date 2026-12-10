#include "OffscreenBatch.h"

namespace origo::sandbox
{
    std::optional<rhi::RhiError> TryCancelOffscreenBatch(rendergraph::ExecutionBatch& batch)
    {
        return batch.Cancel();
    }
}
