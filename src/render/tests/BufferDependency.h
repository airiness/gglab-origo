#pragma once

#include <origo/rendergraph/Execution.h>

namespace origo::render::test
{
    [[nodiscard]] bool Covers(rhi::AccessScope available, rhi::AccessScope required);

    struct BufferDependency
    {
        rendergraph::ResourceIndex resource;
        rendergraph::ResourceRange range;
        rendergraph::AccessLocation earlier;
        rendergraph::AccessLocation later;
        rendergraph::HazardKind kind;
        rhi::AccessScope source;
        rhi::AccessScope destination;

        // A merged read barrier can be attached to an earlier reader of the same version.
        [[nodiscard]] const rendergraph::PlannedBarrier*
        Find(const rendergraph::SynchronizationPlan& plan, const rendergraph::GraphRunRecord& run,
             std::optional<rendergraph::AccessLocation> sharedReader = {}) const;
    };
}
