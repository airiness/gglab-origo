#pragma once

#include <origo/math/Math.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace origo::render
{
    // Independent of scene probes. A completed group stays charged until Poll delivers it.
    struct GeometryWorkBudget
    {
        uint64_t maxOutstandingBytes = 0;
        size_t maxOutstandingGroups = 2;
    };

    enum class WorkAdmission
    {
        Available,
        NotLoaded,
        Unsupported,
        OverLimit,
        Busy,
        AllocationFailed
    };

    struct GeometryWorkAvailability
    {
        WorkAdmission admission;
        GeometryWorkBudget budget;
        uint64_t outstandingBytes;
        size_t outstandingGroups;
        std::optional<uint64_t> requiredBytes{};
        uint32_t capacity = 0;
    };

    struct GeometryWorkBudgetError
    {
        uint64_t requiredBytes;
        size_t requiredGroups;
        GeometryWorkBudget capacity;
    };

    struct GeometryWorkError
    {
        std::string_view resource;
        std::string_view field;
        uint64_t actual;
        uint64_t expected;
        std::optional<uint32_t> itemIndex{};
    };

    enum class GeometryWorkInspection
    {
        Statistics,
        Detailed
    };

    struct GeometryWorkRequest
    {
        GeometryWorkInspection inspection = GeometryWorkInspection::Statistics;
        bool frustumCulling = true;
        // Defaults to materialMapCapacity. Zero still tests and counts every enabled instance.
        std::optional<uint32_t> capacity{};
    };

    enum class GeometryWorkObservationStatus
    {
        None,
        Submitted,
        BudgetFull
    };

    struct GeometryWorkItem
    {
        uint32_t instanceSlot;
        uint32_t sectionIndex;
        uint32_t instanceGeneration;
        uint32_t geometryGeneration;

        bool operator==(const GeometryWorkItem&) const = default;
    };

    struct GeometryWorkStatistics
    {
        uint64_t observedSequence;
        uint32_t testedInstances;
        uint32_t passedInstances;
        uint32_t requestedCount;
        uint32_t invalidInputs;
        uint32_t effectiveCount;
        uint32_t droppedCount;
        uint32_t overflow;
        uint32_t numericFallbacks;
        uint32_t invalidWorkItems;
    };

    enum class GeometryWorkStatus : uint32_t
    {
        Unwritten = 0,
        Success = 1,
        DirectoryGeneration = 2,
        InvalidAddress = 3,
        DirectoryOverlap = 4,
        PositionRange = 5,
        SectionRange = 6,
        InvalidInstance = 7,
        InvalidGeometry = 8,
        BlockRange = 9,
        InvalidMaterial = 10,
        IndexRange = 11,
        NonFinitePosition = 12,
        Unknown = 0xffffffffu
    };

    // Values read by the consumer, not a reconstruction from the current scene.
    struct GeometryWorkCheck
    {
        uint32_t instanceSlot;
        uint32_t instanceGeneration;
        uint32_t sectionIndex;
        uint32_t mapSlot;
        uint32_t geometrySlot;
        uint32_t geometryGeneration;
        uint32_t materialSlot;
        uint32_t materialGeneration;
        uint32_t firstTriangle;
        uint32_t triangleCount;
        uint32_t index0;
        uint32_t index1;
        uint32_t index2;
        GeometryWorkStatus status;
        glm::vec4 localPosition;
        glm::vec4 worldPosition;
    };

    struct GeometryWorkDetails
    {
        GeometryWorkStatistics statistics{};
        // One entry per material map. Both other arrays have exactly capacity entries,
        // including at zero capacity. Only the effective prefix contains work.
        std::vector<GeometryWorkItem> fixed;
        std::vector<GeometryWorkItem> list;
        std::vector<GeometryWorkCheck> checks;
    };
}
