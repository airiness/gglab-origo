#pragma once

#include <origo/render/test/FixedWorkFixture.h>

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
        uint32_t slots;
        std::vector<uint32_t> disabled;
    };

    struct FrustumPlanes
    {
        // Left, right, bottom, top, near.
        std::array<double, 5> maximum;
        std::array<double, 5> margin;
    };

    struct StatisticsFrame
    {
        FrustumInputs inputs;
        SceneViewDesc view;
        GeometryWorkRequest request;
        ScenePublishReceipt receipt;
        SceneRasterStats raster;
    };

    [[nodiscard]] StatisticsFrame SubmitStatistics(
        SceneSession& session, const SceneViewDesc& view, GeometryWorkRequest request = {},
        GeometryWorkObservationStatus expected = GeometryWorkObservationStatus::Submitted);
    GeometryWorkStatistics CheckStatisticsResult(const rhi::Queue& queue,
                                                 const StatisticsFrame& frame,
                                                 const GeometryWorkResult& result,
                                                 std::span<const uint32_t> fallbacks = {});

    struct FrustumReport
    {
        std::vector<uint32_t> retained;
        uint32_t rejected = 0;
        uint32_t uncertain = 0;
        uint32_t extraInstances = 0;
        uint32_t extraSections = 0;
    };

    [[nodiscard]] FrustumInputs CaptureFrustumInputs(const SceneSession& session);
    [[nodiscard]] std::shared_ptr<const ConsumptionInputs>
    CaptureDetailedInputs(const SceneSession& session, bool cull = true);
    void CheckDetailedContents(const FrustumInputs& frozen, const ConsumptionInputs& geometry,
                               GeometryWorkResult result);
    [[nodiscard]] FrustumPlanes EvaluateCorners(const FrustumInstance& instance,
                                                const glm::mat4& worldToClip);

    // Replays only emit the intervals that took a numerical fallback.
    void CheckFallbacks(const FrustumInputs& inputs, const ObservedWork& replay,
                        std::span<const uint32_t> expectedSlots = {}, uint32_t seed = 0);
    FrustumReport CheckFrustumResult(const FrustumInputs& inputs, const ObservedWork& result,
                                     std::span<const uint32_t> fallbackSlots = {},
                                     uint32_t seed = 0, size_t invalidWorkItems = 0);

    void CheckAllResult(const FrustumInputs& inputs, const ObservedWork& result,
                        std::span<const GeometryWorkItem> previous = {},
                        std::optional<uint32_t> invalidSlot = {});
    void CheckReservations(const FrustumInputs& inputs, const ObservedWork& result,
                           std::span<const GeometryWorkItem> expected,
                           std::span<const uint32_t> fallbacks,
                           std::optional<uint32_t> invalidSlot);

    // Expected items are grouped by instance in CPU order, with no holes.
    void CheckCompactBlocks(std::span<const GeometryWorkItem> expected,
                            std::span<const GeometryWorkItem> list);
    void CheckCompactPrefix(std::span<const GeometryWorkItem> expected,
                            std::span<const GeometryWorkItem> prefix);
    void CheckCompactWork(const ObservedWork& result, std::span<const GeometryWorkItem> expected,
                          size_t tested, size_t fallbacks, bool exact,
                          std::span<const GeometryWorkItem> previous = {}, size_t invalid = 0,
                          std::span<const uint32_t> ambiguous = {}, size_t invalidWorkItems = 0);
}
