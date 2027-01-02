#include "Storm.h"

#include <algorithm>
#include <limits>

namespace origo::foundry
{
    namespace
    {
        constexpr uint32_t kShapes = 5;
        constexpr uint32_t kColors = 4;
        constexpr uint32_t kMaxSections = 6;
        // Leave room to replace every object before the preceding deletion retires.
        render::SceneDesc Capacity(uint32_t capacity)
        {
            Require(capacity > 0 && capacity <= 8192, "Window capacity must be 1..8192");
            return {2 * capacity, kShapes * kColors, kColors, 2 * capacity * kMaxSections};
        }

        glm::mat4 Transform(const Object& object)
        {
            auto transform = glm::mat4_cast(object.current.orientation);
            for (int i = 0; i < 3; ++i)
            {
                transform[i] *= object.size;
            }
            transform[3] = glm::dvec4(object.current.position, 1);
            return glm::mat4(transform);
        }

        bool Intersects(const geometry::ProceduralGeometry& mesh, glm::vec3 origin,
                        glm::vec3 direction, float limit)
        {
            float near = 0;
            for (int i = 0; i < 3; ++i)
            {
                const float lo = mesh.boundsMin[i] - origin[i], hi = mesh.boundsMax[i] - origin[i];
                if (direction[i] == 0)
                {
                    if (lo > 0 || hi < 0)
                        return false;
                    continue;
                }
                const float a = lo / direction[i], b = hi / direction[i];
                near = std::max(near, std::min(a, b));
                limit = std::min(limit, std::max(a, b));
            }
            return near <= limit;
        }
    }

    StormScene::StormScene(uint32_t capacity, bool pressure, Frustum* frustum,
                           uint32_t overrideSection)
        : scene(Check(render::RenderScene::Create(
              frustum    ? render::SceneDesc{3, 2, 1, kSpatialMaps}
              : pressure ? render::SceneDesc{capacity, 2, 2, capacity * kFaces}
                         : Capacity(capacity)))),
          m_OverrideSection(overrideSection),
          m_Meshes{geometry::MakePlane(1, 1).value(), geometry::MakeCube(1).value(),
                   geometry::MakeSphere(0.5f, 32, 16).value(),
                   geometry::MakeCylinder(0.5f, 1, 32).value(),
                   geometry::MakeTorus(0.375f, 0.125f, 48, 20).value()}
    {
        if (frustum)
        {
            frustum->Create(scene);
            return;
        }
        if (pressure)
        {
            const auto red = Check(scene.CreateMaterial({{1, 0, 0, 1}}));
            m_Override = Check(scene.CreateMaterial({{0, 1, 0, 1}}));
            auto& pool = m_Geometry[static_cast<size_t>(Shape::Cube)];
            for (size_t i = 0; i < 2; ++i)
            {
                const auto mesh = geometry::MakeCube(i ? 0.75f : 1.f).value();
                std::vector<render::GeometrySection> sections;
                for (const auto& part : mesh.sections)
                {
                    sections.push_back({part.firstTriangle, part.triangleCount, red});
                }
                if (i)
                {
                    const auto tail = sections.back();
                    sections.pop_back();
                    sections.back().triangleCount += tail.triangleCount;
                }
                pool[i] = Check(
                    scene.CreateGeometry({static_cast<uint32_t>(mesh.positions.size()),
                                          static_cast<uint32_t>(mesh.triangleIndices.size() / 3),
                                          mesh.boundsMin, mesh.boundsMax, sections},
                                         {mesh.positions, mesh.triangleIndices, mesh.normals}));
            }
            return;
        }
        constexpr std::array colors{glm::vec4{0.08f, 0.81f, 0.74f, 1},
                                    glm::vec4{1, 0.38f, 0.12f, 1}, glm::vec4{0.54f, 0.39f, 1, 1},
                                    glm::vec4{1, 0.79f, 0.21f, 1}};
        for (size_t c = 0; c < colors.size(); ++c)
        {
            const auto material = Check(scene.CreateMaterial({colors[c]}));
            for (size_t i = 0; i < m_Meshes.size(); ++i)
            {
                const auto& mesh = m_Meshes[i];
                std::vector<render::GeometrySection> sections;
                for (const auto& part : mesh.sections)
                {
                    sections.push_back({part.firstTriangle, part.triangleCount, material});
                }
                Require(sections.size() <= kMaxSections, "Unexpected section count");
                m_Geometry[i][c] = Check(
                    scene.CreateGeometry({static_cast<uint32_t>(mesh.positions.size()),
                                          static_cast<uint32_t>(mesh.triangleIndices.size() / 3),
                                          mesh.boundsMin, mesh.boundsMax, sections},
                                         {mesh.positions, mesh.triangleIndices, mesh.normals}));
            }
        }
    }

    void StormScene::Apply(const World& world, uint64_t sequence, Json& edits)
    {
        for (auto it = active.begin(); it != active.end();)
        {
            if (world.Find(it->first))
            {
                ++it;
                continue;
            }
            const auto instance = it->second.instance;
            Require(!scene.DestroyInstance(instance), "Instance removal failed");
            edits.push_back({"remove", it->first, instance.GetSlot(), instance.GetGeneration()});
            it = active.erase(it);
        }
        // Admission follows stable object IDs regardless of dense storage relocation.
        std::map<ObjectId, const Object*> births;
        for (const auto& object : world.active)
        {
            auto it = active.find(object.id);
            if (it == active.end())
            {
                births.emplace(object.id, &object);
                continue;
            }
            const auto transform = Transform(object);
            auto& current = it->second;
            if (transform != current.transform)
            {
                Require(!scene.SetTransform(current.instance, transform),
                        "Transform update failed");
                current.transform = transform;
                edits.push_back({"update", object.id});
            }
        }
        for (const auto& [id, object] : births)
        {
            const auto geometry =
                m_Geometry.at(static_cast<size_t>(object->shape)).at(object->material);
            const auto transform = Transform(*object);
            const render::MaterialOverride face{m_OverrideSection,
                                                m_Override.value_or(render::MaterialId{})};
            const auto instance = Check(scene.CreateInstance(
                {geometry, transform, true, {&face, m_Override && id == 2 ? 1u : 0u}}));
            active.emplace(id, Binding{instance, geometry, transform, sequence});
            edits.push_back({"create", id, instance.GetSlot(), instance.GetGeneration(),
                             geometry.GetSlot(), geometry.GetGeneration(), object->material,
                             static_cast<int>(object->shape)});
        }
    }

    void StormScene::BindSecond(bool uneven, uint64_t sequence, Json& edits)
    {
        auto& cube = active.at(2);
        const auto mesh = m_Geometry[static_cast<size_t>(Shape::Cube)][uneven ? 1 : 0];
        if (cube.geometry == mesh)
        {
            return;
        }
        const render::MaterialOverride face{1, m_Override.value()};
        Require(!scene.SetInstanceGeometry(cube.instance, mesh, {&face, 1}), "Cube rebind failed");
        cube.geometry = mesh;
        cube.first = sequence;
        edits.push_back({"rebind", 2, mesh.GetSlot(), mesh.GetGeneration()});
    }

    void StormScene::Pick(const World& world, glm::vec3 origin, glm::vec3 direction)
    {
        selected.reset();
        float nearest = std::numeric_limits<float>::infinity();
        for (const auto& [id, binding] : active)
        {
            const auto& object = *world.Find(id);
            const auto& mesh = m_Meshes.at(static_cast<size_t>(object.shape));
            const auto inverse = glm::inverse(binding.transform);
            const glm::vec3 local = inverse * glm::vec4(origin, 1);
            // Keep the world ray parameter when transforming to object space.
            const glm::vec3 ray = inverse * glm::vec4(direction, 0);
            if (!Intersects(mesh, local, ray, nearest))
                continue;
            for (uint32_t i = 0; i < mesh.sections.size(); ++i)
            {
                const auto& part = mesh.sections[i];
                for (uint32_t j = part.firstTriangle; j < part.firstTriangle + part.triangleCount;
                     ++j)
                {
                    const auto vertex = [&](uint32_t corner)
                    { return mesh.positions[mesh.triangleIndices[3 * j + corner]]; };
                    const auto a = vertex(0);
                    const auto u = vertex(1) - a, v = vertex(2) - a;
                    const auto cross = glm::cross(ray, v);
                    const float det = glm::dot(u, cross);
                    if (det == 0)
                        continue;
                    const auto delta = local - a;
                    const auto perp = glm::cross(delta, u);
                    const float x = glm::dot(delta, cross) / det, y = glm::dot(ray, perp) / det;
                    const float distance = glm::dot(v, perp) / det;
                    if (x >= 0 && y >= 0 && x + y <= 1 && distance > 0 && distance < nearest)
                    {
                        nearest = distance;
                        selected = Selection{id,
                                             object.key,
                                             object.birth,
                                             world.tick,
                                             binding,
                                             i,
                                             origin + direction * distance,
                                             {}};
                    }
                }
            }
        }
    }

    std::optional<render::SceneSection> StormScene::Inspect() const
    {
        if (selected)
        {
            return render::SceneSection{selected->binding.instance, selected->section};
        }
        return {};
    }

    void StormScene::Published(const render::ScenePublishReceipt& receipt)
    {
        inputs.reset();
        stale = false;
        if (auto* ref = std::get_if<std::shared_ptr<const render::SceneBindingInputs>>(
                &receipt.bindingInputs))
        {
            inputs = **ref;
            Require(inputs->binding.target == Inspect() && inputs->sequence == receipt.sequence &&
                        inputs->revision == receipt.revision &&
                        inputs->binding.geometry == selected->binding.geometry,
                    "Wrong selected publication");
        }
        if (auto* reason = std::get_if<render::SceneErrorKind>(&receipt.bindingInputs))
        {
            stale = *reason == render::SceneErrorKind::StaleId;
        }
    }
}
