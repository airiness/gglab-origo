#include <origo/viewer/ViewerScene.h>

#include <origo/viewer/CourtyardShot.h>
#include "SceneResult.h"

#include <origo/core/Require.h>
#include <origo/geometry/ProceduralGeometry.h>

#include <glm/ext/matrix_transform.hpp>

#include <initializer_list>
#include <utility>

namespace origo::viewer
{
    namespace
    {
        struct Mesh
        {
            render::GeometryId geometry;
            size_t sectionCount;
        };

        Mesh AddMesh(render::RenderScene& scene, std::optional<geometry::ProceduralGeometry> mesh,
                     std::initializer_list<render::MaterialId> materials)
        {
            core::Require(mesh.has_value(), "Could not generate courtyard mesh");
            core::Require(mesh->sections.size() == materials.size(),
                          "Courtyard material list must cover every mesh section");
            std::vector<render::GeometrySection> sections;
            sections.reserve(materials.size());
            auto material = materials.begin();
            for (const auto& range : mesh->sections)
            {
                sections.push_back({range.firstTriangle, range.triangleCount, *material++});
            }
            const render::GeometryDesc desc{static_cast<uint32_t>(mesh->positions.size()),
                                            static_cast<uint32_t>(mesh->triangleIndices.size() / 3),
                                            mesh->boundsMin, mesh->boundsMax, sections};
            return {TakeScene(scene.CreateGeometry(
                        desc, {mesh->positions, mesh->triangleIndices, mesh->normals})),
                    sections.size()};
        }

        glm::mat4 Place(glm::vec3 position, glm::vec3 scale = glm::vec3(1), float yawDegrees = 0,
                        float tiltDegrees = 0)
        {
            auto transform = glm::translate(glm::mat4(1), position);
            transform = glm::rotate(transform, glm::radians(yawDegrees), glm::vec3(0, 1, 0));
            transform = glm::rotate(transform, glm::radians(tiltDegrees), glm::vec3(1, 0, 0));
            return glm::scale(transform, scale);
        }
    }

    ViewerScene ViewerScene::CreateCourtyardForShot(CourtyardShot shot)
    {
        auto courtyard = CreateCourtyard(GetShotTime(shot));
        if (shot == CourtyardShot::ReverseEdited)
        {
            const auto selected = courtyard.GetSelected().id;
            core::Require(courtyard.Select(courtyard.m_Spin->instance),
                          "Missing Amber block for shot");
            // Move the rotating block off its plinth and onto the paving without changing its pose.
            if (const auto error = courtyard.SetSelectedTranslation({-3.4f, 0.749f, 1.85f}))
            {
                throw std::runtime_error(FormatError(*error));
            }
            core::Require(courtyard.Select(selected), "Could not restore courtyard selection");
        }
        return courtyard;
    }

    ViewerScene ViewerScene::CreateCourtyard(double animationTime)
    {
        constexpr uint32_t kMeshes = 5;
        constexpr uint32_t kMaterials = 8;
        auto scene = TakeScene(render::RenderScene::Create(
            {kCourtyardInstances, kMeshes, kMaterials, kCourtyardMapCapacity}));
        std::vector<SceneMaterial> materials;
        materials.reserve(kMaterials);
        const auto addMaterial = [&](const char* label, glm::vec3 color)
        {
            const auto id = TakeScene(scene.CreateMaterial({glm::vec4(color, 1)}));
            materials.push_back({id, label});
            return id;
        };
        const auto paving = addMaterial("Paving", {0.055f, 0.073f, 0.08f});
        const auto stone = addMaterial("Stone", {0.105f, 0.116f, 0.13f});
        const auto limestone = addMaterial("Limestone", {0.24f, 0.22f, 0.19f});
        const auto sand = addMaterial("Sand", {0.56f, 0.28f, 0.09f});
        const auto gold = addMaterial("Ochre", {0.75f, 0.48f, 0.17f});
        const auto glass = addMaterial("Sea glass", {0.055f, 0.44f, 0.38f});
        const auto porcelain = addMaterial("Porcelain", {0.32f, 0.48f, 0.66f});
        const auto clay = addMaterial("Clay", {0.45f, 0.18f, 0.13f});

        const auto ground = AddMesh(scene, geometry::MakePlane(14, 10), {paving});
        const auto plinth =
            AddMesh(scene, geometry::MakeCylinder(1, 1, 32), {stone, stone, limestone});
        const auto ring = AddMesh(scene, geometry::MakeTorus(1.18f, 0.22f, 48, 20), {glass});
        const auto block =
            AddMesh(scene, geometry::MakeCube(1.4f), {sand, gold, gold, clay, sand, gold});
        const auto orb = AddMesh(scene, geometry::MakeSphere(0.84f, 32, 16), {porcelain});
        std::vector<SceneInstance> instances;
        instances.reserve(kCourtyardInstances);
        const auto place = [&](Mesh mesh, std::string_view name, const char* label,
                               const glm::mat4& transform,
                               std::optional<render::MaterialOverride> accent = {})
        {
            const auto overrides = accent ? std::span<const render::MaterialOverride>(&*accent, 1)
                                          : std::span<const render::MaterialOverride>{};
            const auto id =
                TakeScene(scene.CreateInstance({mesh.geometry, transform, true, overrides}));
            auto& instance = instances.emplace_back(
                SceneInstance{id, mesh.geometry, name, label, transform, true,
                              std::vector<std::optional<render::MaterialId>>(mesh.sectionCount)});
            if (accent)
            {
                instance.overrides.at(accent->sectionIndex) = accent->material;
            }
            return id;
        };
        place(ground, "paving", "Paving", glm::mat4(1));
        place(plinth, "ring-plinth", "Ring plinth",
              Place({0, 0.65f, -0.65f}, {1.12f, 1.3f, 1.12f}));
        const auto center = place(ring, "standing-ring", "Standing ring",
                                  Place({0, 2.68f, -0.65f}, glm::vec3(1), -10, 82));
        place(plinth, "block-plinth", "Block plinth", Place({-3.4f, 0.38f, -0.15f}, {1, 0.76f, 1}));
        const auto amberTransform = Place({-3.4f, 1.51f, -0.15f}, {1, 1.07f, 1}, 24);
        const auto amber = place(block, "amber-block", "Amber block", amberTransform);
        place(plinth, "orb-plinth", "Orb plinth",
              Place({3.25f, 0.52f, -1.2f}, {1.05f, 1.04f, 1.05f}));
        place(orb, "porcelain-orb", "Porcelain orb", Place({3.25f, 1.88f, -1.2f}));
        place(block, "echo-block", "Echo block",
              Place({-1.9f, 0.392f, 2.15f}, glm::vec3(0.56f), -18),
              render::MaterialOverride{4, glass});
        place(orb, "echo-orb", "Echo orb", Place({2.55f, 0.6048f, 2.0f}, glm::vec3(0.72f)),
              render::MaterialOverride{0, gold});
        ViewerScene courtyard{"First World courtyard", std::move(scene), std::move(instances),
                              std::move(materials), center};
        courtyard.m_Spin.emplace(SculptureSpin{amber, amberTransform});
        if (const auto error = courtyard.SetAnimationTime(animationTime))
        {
            throw std::runtime_error(FormatError(*error));
        }
        return courtyard;
    }
}
