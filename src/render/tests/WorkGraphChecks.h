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
        enum class Kind
        {
            MissingVisibility,
            WrongContent
        };

        WorkBarrierFailure(const SceneGraphDiagnostics& snapshot, WorkDependency required,
                           Kind kind = Kind::MissingVisibility);
        WorkDependency dependency;
        Kind kind;
    };

    void CheckWorkGraph(const FixedWorkSubmission& frame);
    // Positive-capacity, resident Detailed controls without probes or other copies.
    void CheckResidentRecording(const ScenePublishReceipt& receipt, uint32_t maps,
                                uint32_t capacity, GeometryWorkObservationStatus status,
                                uint32_t recordedInstances = 0);
}
