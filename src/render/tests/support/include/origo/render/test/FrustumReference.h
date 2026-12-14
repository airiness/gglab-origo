#pragma once

#include <origo/render/SceneSession.h>

namespace origo::render::test
{
    struct FrustumInstance
    {
        GeometryWorkItem first;
        uint32_t base;
        uint32_t sections;
        glm::mat4 objectToWorld;
        glm::vec3 boundsMin;
        glm::vec3 boundsMax;
    };

    struct FrustumInputs
    {
        uint64_t sceneId;
        uint64_t revision;
        uint32_t maps;
        std::vector<FrustumInstance> instances;
    };

    struct FrustumPlanes
    {
        // Left, right, bottom, top, near.
        std::array<double, 5> maximum;
        std::array<double, 5> margin;
    };

    struct FrustumReport
    {
        std::vector<uint32_t> retained;
        uint32_t rejected = 0;
        uint32_t uncertain = 0;
        uint32_t extraInstances = 0;
        uint32_t extraSections = 0;
    };

    [[nodiscard]] FrustumInputs CaptureFrustumInputs(const SceneSession& session);
    [[nodiscard]] FrustumPlanes EvaluateCorners(const FrustumInstance& instance,
                                                const glm::mat4& worldToClip);

    // Replays only emit the intervals that took a numerical fallback.
    void CheckFallbacks(const FrustumInputs& inputs, const GeometryWorkResult& replay,
                        std::span<const uint32_t> expectedSlots = {}, uint32_t seed = 0);
    FrustumReport CheckFrustumResult(const FrustumInputs& inputs, const GeometryWorkResult& result,
                                     std::span<const uint32_t> fallbackSlots = {},
                                     uint32_t seed = 0);

    // Expected items are grouped by instance in CPU order, with no holes.
    void CheckCompactBlocks(std::span<const GeometryWorkItem> expected,
                            std::span<const GeometryWorkItem> list);
    void CheckCompactWork(const GeometryWorkResult& result,
                          std::span<const GeometryWorkItem> expected, size_t tested,
                          size_t fallbacks, bool exact);
}
