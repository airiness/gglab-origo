#include "SceneGpu.h"

namespace origo::render::detail
{
    std::optional<rhi::RhiError> SceneGpu::Work::CancelBatch()
    {
        return m_Batch->Cancel();
    }
}
