#pragma once

#include <origo/capture/Submission.h>

#include <array>

namespace origo::capture
{
    // A bounded projection of the registered scene commands. Indices are scoped to
    // the primary graph. Bindings describe logical accesses, never descriptor slots.
    struct CommandKey
    {
        uint64_t index, pass, program, variant;
    };

    struct BufferAccess
    {
        uint64_t access, resource, input;
        std::optional<uint64_t> output, producer;
        uint64_t offsetBytes, sizeBytes;
        uint32_t strideBytes, kind;
    };

    struct WorkDispatch
    {
        CommandKey key;
        std::array<uint32_t, 3> groups;
        uint32_t capacity;
        BufferAccess counts;
    };

    struct WorkCommands
    {
        WorkDispatch append, finalize;
        bool frustumCulling;
        BufferAccess bucket;
    };

    struct SectionDraw
    {
        CommandKey key;
        uint32_t instanceSlot, sectionIndex, firstIndex;
        uint32_t firstVertex, vertexCount, firstInstance, instanceCount;
        BufferAccess geometryData;
    };

    struct ObjectKey
    {
        uint32_t slot, generation;
        bool operator==(const ObjectKey&) const = default;
    };

    struct SectionBinding
    {
        ObjectKey instance;
        uint32_t section;
        ObjectKey geometry, defaultMaterial;
        std::optional<ObjectKey> overrideMaterial;
        ObjectKey effectiveMaterial;
        bool operator==(const SectionBinding&) const = default;
    };

    struct OverrideEdit
    {
        uint64_t revision;
        std::optional<ObjectKey> previous;
        SectionBinding binding;
    };

    struct MapUpload
    {
        uint64_t revision;
        uint32_t slot;
        ObjectKey material;
        uint64_t sizeBytes;
    };

    // FP32 bit patterns, column-major matrix. The scene comes from the publication.
    using Triangle = std::array<uint32_t, 3>;
    using Words = std::array<uint32_t, 4>;

    struct SectionInputs
    {
        SectionBinding binding;
        uint32_t mapSlot, firstTriangle, triangleCount;
        Triangle indices, position;
        std::array<uint32_t, 16> objectToWorld;
        Words linearRgba;
        bool rasterEnabled;
        std::optional<MapUpload> upload;
    };

    struct SectionCheck
    {
        uint32_t listIndex;
        ObjectKey instance, geometry, material;
        uint32_t section, mapSlot, firstTriangle, triangleCount;
        Triangle indices;
        Words localPosition, worldPosition;
    };

    enum class ResourceTarget
    {
        None,
        CountsBeforeFinalize,
        BucketAfterFinalize,
        CountsAroundAppend
    };

    struct HeaderSample
    {
        uint64_t pass, resource, version;
        Words words;
    };

    // Both copies of an in-place update settle together at the original Work delivery.
    struct SceneResults
    {
        std::optional<Words> counts;
        std::optional<HeaderSample> before, after;
        std::optional<SectionCheck> check;
    };

    struct SceneEvidence
    {
        GraphId primary;
        Publication publication;
        std::array<uint64_t, 4> uploadCounts;
        uint64_t uploadBytes;
        Delivery commands = Delivery::NotSelected;
        std::optional<WorkCommands> work;
        std::optional<SectionDraw> draw;
        Delivery inputs = Delivery::NotSelected;
        std::optional<SectionInputs> section;
        std::optional<OverrideEdit> edit;
        ResourceTarget target = ResourceTarget::None;
        Delivery resource = Delivery::NotSelected;
        SceneResults results{};
    };
}
