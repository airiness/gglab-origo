#pragma once

#include <origo/math/Math.h>
#include <origo/render/SceneObjectId.h>

#include <array>
#include <cstdint>
#include <optional>

namespace origo::render
{
    struct SceneSection
    {
        InstanceId instance;
        uint32_t sectionIndex;

        bool operator==(const SceneSection&) const = default;
    };

    struct SceneSectionBinding
    {
        SceneSection target;
        GeometryId geometry;
        MaterialId defaultMaterial;
        std::optional<MaterialId> overrideMaterial;
        MaterialId effectiveMaterial;

        bool operator==(const SceneSectionBinding&) const = default;
    };

    // Issued at acceptance, even if the map already contains the effective material.
    struct SceneOverrideEdit
    {
        uint64_t revision;
        std::optional<MaterialId> previousOverride;
        SceneSectionBinding binding;
    };

    // One encoded scatter update. Its revision can precede the published revision.
    struct SceneMapUpload
    {
        uint64_t revision;
        uint32_t slot;
        uint32_t materialSlot;
        uint32_t materialGeneration;
        uint64_t sizeBytes;
    };

    // One section of one publication. The first triangle and its first position are
    // the inputs used by the Detailed consumer. All values outlive the scene.
    struct SceneBindingInputs
    {
        uint64_t sequence;
        uint64_t revision;
        SceneSectionBinding binding;
        uint32_t mapSlot;
        uint32_t firstTriangle;
        uint32_t triangleCount;
        std::array<uint32_t, 3> indices;
        glm::vec3 position;
        glm::mat4 objectToWorld;
        glm::vec4 linearRgba;
        bool rasterEnabled;
        std::optional<SceneMapUpload> upload{};
    };
}
