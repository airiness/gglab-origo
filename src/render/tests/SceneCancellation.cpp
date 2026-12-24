#include <origo/render/test/SceneCancellation.h>

#include "SceneGpu.h"

namespace origo::render::detail
{
    std::optional<rhi::RhiError> SceneGpu::Work::CancelBatch()
    {
        // A quarantined publication must settle through the real RHI fault path.
        if (auto* control = test::CancelControl::active;
            control && !m_Gpu.m_Scene.IsPublicationUnknown())
        {
            if (!control->attempts++)
            {
                control->original = &*m_Batch;
            }
            core::Require(control->original == &*m_Batch && m_Batch->HasPendingList(),
                          "Cancellation must keep the same batch and list until settlement");
            if (control->beforeCancel)
            {
                control->beforeCancel();
            }
            if (!control->allow)
            {
                return rhi::RhiError{"fake cancel", "retain this batch for the next attempt"};
            }
            test::CancelControl::active = nullptr;
        }
        return m_Batch->Cancel();
    }
}
