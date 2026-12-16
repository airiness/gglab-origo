#pragma once

#include <origo/render/SceneSubmission.h>

namespace origo::render
{
    struct GeometryWorkFailure
    {
        SceneSessionError error;
        // Complete, identity-checked data for a rejected Detailed observation only.
        // Statistics failures report the offending field only. Failed mappings,
        // missing copies and sequence or count structure errors have no evidence.
        std::optional<GeometryWorkDetails> evidence{};
    };

    struct GeometryWorkResult
    {
        ScenePublishReceipt publication;
        SceneViewDesc view;
        glm::mat4 worldToClip;
        GeometryWorkRequest request;
        uint32_t materialMapCapacity;
        uint32_t capacity;
        std::variant<GeometryWorkStatistics, GeometryWorkDetails, GeometryWorkFailure> value;
    };
}
