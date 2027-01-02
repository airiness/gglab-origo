#include "SceneAdapter.h"

#include <origo/geometry/ProceduralGeometry.h>

namespace origo::foundry
{
    namespace
    {
        constexpr ObjectId kSecondCube = 2;

        Json Material(std::optional<render::MaterialId> id)
        {
            return id ? Identity(*id) : Json(nullptr);
        }
    }

    SceneAdapter::SceneAdapter(render::RenderScene& scene, Json& history, const Plan& plan)
        : m_Scene(scene), m_History(history), m_Plan(plan)
    {
        const std::array colors{glm::vec4{1, 0, 0, 1}, glm::vec4{0, 1, 0, 1}};
        for (size_t i = 0; i < colors.size(); ++i)
        {
            m_Materials[i] = Take(scene.CreateMaterial({colors[i]}));
            history["materials"].push_back(
                {{"id", Identity(m_Materials[i])}, {"rgba", Bits(colors[i])}});
        }
        // Keep the exact immutable inputs under the returned IDs. A Work key alone
        // cannot distinguish the two first-generation meshes.
        constexpr std::array sides{1.0f, 0.75f};
        for (size_t i = 0; i < sides.size(); ++i)
        {
            const auto mesh = geometry::MakeCube(sides[i]).value();
            std::vector<render::GeometrySection> sections;
            Json record;
            for (const auto& section : mesh.sections)
            {
                sections.push_back(
                    {section.firstTriangle, section.triangleCount, m_Materials.front()});
            }
            if (i == 1 && plan.name == "uneven")
            {
                // Combine the last two faces without changing the index stream.
                const auto tail = sections.back();
                sections.pop_back();
                sections.back().triangleCount += tail.triangleCount;
            }
            for (const auto& section : sections)
            {
                record["sections"].push_back(
                    {section.firstTriangle, section.triangleCount, Identity(m_Materials.front())});
            }
            const render::GeometryDesc desc{static_cast<uint32_t>(mesh.positions.size()),
                                            static_cast<uint32_t>(mesh.triangleIndices.size() / 3),
                                            mesh.boundsMin, mesh.boundsMax, sections};
            m_Geometries[i] =
                Take(scene.CreateGeometry(desc, {mesh.positions, mesh.triangleIndices}));
            record["id"] = Identity(m_Geometries[i]);
            record["box"] = {Bits(desc.boundsMin), Bits(desc.boundsMax)};
            record["indices"] = mesh.triangleIndices;
            for (const auto& vertex : mesh.positions)
            {
                record["positions"].push_back(Bits(vertex));
            }
            history["meshes"].push_back(std::move(record));
        }
        history["edits"] = Json::array();
    }

    Target SceneAdapter::Warmup() const
    {
        // Zero is reserved for the host. Simulation IDs begin at one.
        return {{0, Desired{glm::mat4(1), m_Geometries.front(), {}}}};
    }

    Target SceneAdapter::Sample(const World& world, Appearance appearance) const
    {
        Target result;
        for (const auto& object : world.active)
        {
            Require(object.shape == Shape::Cube && !object.material,
                    "Expected fixed-material cubes");
            auto transform = glm::mat4_cast(object.current.orientation);
            for (int i = 0; i < 3; ++i)
            {
                transform[i] *= object.size;
            }
            transform[3] = glm::dvec4(object.current.position, 1);
            std::optional<render::MaterialId> material;
            if (appearance.faceMaterial)
            {
                material = m_Materials.at(*appearance.faceMaterial);
            }
            const bool selected = m_Plan.IsPressure() && object.id == kSecondCube;
            const size_t mesh = selected && m_Plan.name == "uneven" ? 1 : appearance.mesh;
            if (selected)
            {
                material = m_Materials.at(1);
            }
            result.emplace(object.id,
                           Desired{glm::mat4(transform), m_Geometries.at(mesh), material});
        }
        return result;
    }

    std::optional<render::SceneSection> SceneAdapter::Selection() const
    {
        if (m_Accepted.empty())
        {
            return {};
        }
        const auto& binding =
            m_Plan.IsPressure() ? m_Accepted.at(kSecondCube) : m_Accepted.rbegin()->second;
        return render::SceneSection{binding.instance, kFace};
    }

    std::optional<render::SceneError> SceneAdapter::Apply(const Target& target,
                                                          render::SceneSession& session)
    {
        const auto record = [&](const char* action, ObjectId id, const Binding& binding)
        {
            auto state = session.GetState();
            m_History["edits"].push_back({{"action", action},
                                          {"object", id},
                                          {"id", Identity(binding.instance)},
                                          {"geometry", Identity(binding.value.geometry)},
                                          {"transform", Bits(binding.value.transform)},
                                          {"override", Material(binding.value.faceMaterial)},
                                          {"revision", state.acceptedRevision},
                                          {"after", state.sequence}});
        };
        for (auto it = m_Accepted.begin(); it != m_Accepted.end();)
        {
            if (target.contains(it->first))
            {
                ++it;
                continue;
            }
            if (auto error = m_Scene.DestroyInstance(it->second.instance))
            {
                return error;
            }
            record("remove", it->first, it->second);
            it = m_Accepted.erase(it);
        }
        for (const auto& [id, wanted] : target)
        {
            const auto it = m_Accepted.find(id);
            if (it == m_Accepted.end())
            {
                continue;
            }
            auto& binding = it->second;
            auto& value = binding.value;
            if (value.transform != wanted.transform)
            {
                if (auto error = m_Scene.SetTransform(binding.instance, wanted.transform))
                {
                    return error;
                }
                value.transform = wanted.transform;
                record("move", id, binding);
            }
            if (value.geometry != wanted.geometry)
            {
                // Replace overrides atomically when changing the mesh.
                const render::MaterialOverride face{
                    kFace, wanted.faceMaterial.value_or(render::MaterialId{})};
                if (auto error = m_Scene.SetInstanceGeometry(
                        binding.instance, wanted.geometry, {&face, wanted.faceMaterial ? 1u : 0u}))
                {
                    return error;
                }
                value = wanted;
                record("rebind", id, binding);
            }
            else if (value.faceMaterial != wanted.faceMaterial)
            {
                if (auto error = m_Scene.SetMaterialOverride(binding.instance, kFace,
                                                             wanted.faceMaterial, &m_LastEdit))
                {
                    return error;
                }
                value.faceMaterial = wanted.faceMaterial;
                record("override", id, binding);
                auto& row = m_History["edits"].back();
                const auto& edit = m_LastEdit.value();
                Require(edit.revision == session.GetState().acceptedRevision &&
                            edit.binding.target.instance == binding.instance &&
                            edit.binding.overrideMaterial == value.faceMaterial,
                        "Wrong accepted override");
                row["previous"] = Material(edit.previousOverride);
                row["section"] = edit.binding.target.sectionIndex;
                row["effective"] = Identity(edit.binding.effectiveMaterial);
            }
        }
        for (const auto& [id, wanted] : target)
        {
            if (m_Accepted.contains(id))
            {
                continue;
            }
            const render::MaterialOverride face{kFace,
                                                wanted.faceMaterial.value_or(render::MaterialId{})};
            auto result = m_Scene.CreateInstance({wanted.geometry,
                                                  wanted.transform,
                                                  m_Plan.name != "disabled",
                                                  {&face, wanted.faceMaterial ? 1u : 0u}});
            if (auto* error = std::get_if<render::SceneError>(&result))
            {
                auto& row = m_History["rejections"].emplace_back(
                    Json{{"object", id},
                         {"field", error->field},
                         {"accepted", Size()},
                         {"after", session.GetState().sequence},
                         {"revision", session.GetState().acceptedRevision}});
                if (error->materialMap)
                {
                    const auto& map = *error->materialMap;
                    row["map"] = {map.requestedEntries, map.capacity, map.largestFreeRange};
                }
                return *error;
            }
            const auto [it, inserted] =
                m_Accepted.emplace(id, Binding{std::get<render::InstanceId>(result), wanted});
            Require(inserted, "Duplicate object");
            record("create", id, it->second);
            if (m_Plan.name == "disabled")
            {
                m_History["edits"].back()["rasterEnabled"] = false;
            }
        }
        return {};
    }

    void SceneAdapter::Commit(const render::ScenePublishReceipt& receipt,
                              render::SceneSessionState state)
    {
        Require(state.sceneId == receipt.sceneId && state.sequence == receipt.sequence &&
                    receipt.sequence == m_PublishedSequence + 1 &&
                    state.publishedRevision == receipt.revision &&
                    receipt.revision == state.acceptedRevision,
                "Publication differs from accepted state");
        // Each accepted edit belongs to the first successful publication following it.
        // The edit prefix also represents intermediate releases without a view.
        m_PublishedSequence = receipt.sequence;
        m_LastEdit.reset();
    }
}
