#pragma once

#include "MaterialMapAllocator.h"

#include <origo/math/Math.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace origo::render::detail
{
    enum class SceneObjectKind
    {
        Instance,
        Geometry,
        Material
    };

    struct SceneObjectSlot
    {
        SceneObjectKind kind;
        uint32_t slot;
    };

    struct SceneReferences
    {
        std::vector<SceneObjectSlot> objects;
        std::vector<MaterialMapRange> materialMaps;
    };

    // These records describe the CPU update. Encoding the shader ABI is a separate operation.
    struct SceneInstanceRecord
    {
        uint32_t generation = 0;
        uint32_t geometrySlot = 0;
        uint32_t geometryGeneration = 0;
        bool rasterEnabled = false;
        glm::mat4 objectToWorld{0.0f};
        uint32_t materialMapBase = 0;

        bool operator==(const SceneInstanceRecord&) const = default;
    };

    struct GeometryData
    {
        std::vector<glm::vec3> positions;
        std::vector<uint32_t> triangleIndices;
        std::vector<glm::vec3> normals;
    };

    struct SceneGeometryRecord
    {
        uint32_t generation = 0;
        uint32_t vertexCount = 0;
        uint32_t triangleCount = 0;
        uint32_t sectionCount = 0;
        glm::vec3 boundsMin{0.0f};
        glm::vec3 boundsMax{0.0f};
        std::shared_ptr<const GeometryData> data{};
    };

    struct SceneMaterialRecord
    {
        uint32_t generation = 0;
        glm::vec4 linearRgba{0.0f};
    };

    template <typename Record> struct SceneObjectWrite
    {
        uint32_t slot;
        uint64_t revision;
        Record record;
    };

    struct SceneMaterialMapWrite
    {
        uint32_t slot;
        uint32_t instanceSlot;
        uint64_t allocation;
        uint32_t section;
        uint64_t revision;
        uint32_t materialSlot;
        uint32_t materialGeneration;
    };

    struct FrozenSceneUpdate
    {
        uint64_t revision = 0;
        std::vector<SceneObjectWrite<SceneInstanceRecord>> instances;
        std::vector<SceneObjectWrite<SceneGeometryRecord>> geometries;
        std::vector<SceneObjectWrite<SceneMaterialRecord>> materials;
        std::vector<SceneMaterialMapWrite> materialMaps;
    };

    // The submit adapter supplies a point only for successfully admitted work.
    struct SceneCompletionPoint
    {
        uint64_t queue = 0;
        uint64_t value = 0;
    };

    enum class SceneSubmitStatus
    {
        Submitted,
        NotEnqueued,
        CancelOnly,
        CancelPending,
        Cancelled,
        ExecutionUnknown
    };

    struct SceneSubmitResult
    {
        SceneSubmitStatus status;
        SceneCompletionPoint point{};
    };

    enum class SceneCompletionStatus
    {
        Pending,
        Completed,
        ExecutionUnknown
    };

    struct PublishedScene
    {
        uint64_t revision;
        SceneCompletionPoint point;
        std::shared_ptr<const SceneReferences> references;
    };

    struct SceneReadToken
    {
        uint64_t sceneId;
        uint64_t useId;
    };

    struct SceneUse
    {
        enum class Phase
        {
            Prepared,
            Retry,
            CancelOnly
        };

        uint64_t id;
        std::shared_ptr<const SceneReferences> references;
        std::vector<SceneObjectSlot> tombstones;
        bool publishesScene = false;
        Phase phase = Phase::Prepared;
        std::optional<SceneCompletionPoint> point{};
    };
}
