#pragma once

#include <origo/render/test/FixedWorkFixture.h>

#include <stdexcept>

namespace origo::render::test
{
    struct WorkDependency
    {
        rendergraph::ResourceIndex resource;
        rendergraph::PassIndex producer;
        std::optional<rendergraph::PassIndex> consumer; // Empty for a host export.
        rhi::AccessScope source;
        rhi::AccessScope destination;

        bool operator==(const WorkDependency&) const = default;
    };

    struct WorkBarrierFailure final : std::runtime_error
    {
        WorkBarrierFailure(const SceneGraphDiagnostics& snapshot, WorkDependency required);
        WorkDependency dependency;
    };

    void CheckWorkGraph(const FixedWorkSubmission& frame);
}
