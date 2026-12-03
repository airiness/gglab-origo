#pragma once

#include "MaterialMapAllocator.h"

#include <origo/render/RenderScene.h>

#include <limits>
#include <vector>

namespace origo::render
{
    struct RenderScene::Impl
    {
        template <typename Record> struct ObjectSlot
        {
            std::optional<Record> value;
            uint64_t dirtyRevision = 0;
            uint32_t generation = 1;

            bool operator==(const ObjectSlot&) const = default;
        };

        struct Material
        {
            glm::vec4 linearRgba;
            uint64_t references = 0;

            bool operator==(const Material&) const = default;
        };

        struct Geometry
        {
            uint32_t vertexCount;
            uint32_t triangleCount;
            glm::vec3 boundsMin;
            glm::vec3 boundsMax;
            std::vector<GeometrySection> sections;
            uint64_t references = 0;

            bool operator==(const Geometry&) const = default;
        };

        struct InstanceSection
        {
            MaterialId material;
            std::optional<MaterialId> overrideMaterial{};
            uint64_t dirtyRevision = 0;

            bool operator==(const InstanceSection&) const = default;
        };

        struct Instance
        {
            GeometryId geometry;
            glm::mat4 objectToWorld;
            bool rasterEnabled;
            detail::MaterialMapRange materialMap;
            // Each edit acquires at most one range, so its revision identifies the allocation.
            // Pending writes use that identity and the index in sections.
            uint64_t materialMapId;
            std::vector<InstanceSection> sections;

            bool operator==(const Instance&) const = default;
        };

        explicit Impl(const SceneDesc& value) : desc(value), materialMaps(value.materialMapCapacity)
        {
        }

        template <typename Id, typename Record>
        [[nodiscard]] static std::optional<SceneError>
        ValidateId(const Impl* scene, Id id, std::vector<ObjectSlot<Record>> Impl::* slots,
                   std::string_view operation, std::string_view field = "id")
        {
            if (!scene)
            {
                return SceneError{SceneErrorKind::InvalidScene, operation, field, id};
            }
            if (id.GetGeneration() == 0)
            {
                return SceneError{SceneErrorKind::InvalidId, operation, field, id};
            }
            if (id.GetSceneId() != scene->id)
            {
                return SceneError{SceneErrorKind::ForeignScene, operation, field, id};
            }
            const auto& objects = scene->*slots;
            if (id.GetSlot() >= objects.size())
            {
                return SceneError{SceneErrorKind::InvalidId, operation, field, id};
            }
            const auto& entry = objects[id.GetSlot()];
            if (!entry.value || entry.generation != id.GetGeneration())
            {
                return SceneError{SceneErrorKind::StaleId, operation, field, id};
            }
            return std::nullopt;
        }

        [[nodiscard]] std::optional<SceneError> CheckRevision(std::string_view operation) const
        {
            if (acceptedRevision == std::numeric_limits<uint64_t>::max())
            {
                return SceneError{SceneErrorKind::OutOfCapacity, operation, "acceptedRevision"};
            }
            return std::nullopt;
        }

        [[nodiscard]] SceneError MapCapacityError(std::string_view operation, uint32_t length,
                                                  decltype(SceneError::object) object) const
        {
            return {SceneErrorKind::OutOfCapacity,
                    operation,
                    "materialMapCapacity",
                    object,
                    {},
                    MaterialMapCapacityError{length, desc.materialMapCapacity,
                                             materialMaps.GetStats().largestFreeRange}};
        }

        [[nodiscard]] std::optional<SceneError>
        BuildSections(const Geometry& geometry, std::span<const MaterialOverride> overrides,
                      std::string_view operation, decltype(SceneError::object) object,
                      std::vector<InstanceSection>& result) const;

        SceneDesc desc;
        uint64_t id = 0;
        uint64_t acceptedRevision = 0;
        std::vector<ObjectSlot<Material>> materials;
        std::vector<ObjectSlot<Geometry>> geometries;
        std::vector<ObjectSlot<Instance>> instances;
        detail::MaterialMapAllocator materialMaps;
    };
}
