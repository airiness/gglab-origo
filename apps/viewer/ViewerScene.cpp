#include "ViewerScene.h"

#include "ViewerError.h"

#include <algorithm>
#include <utility>

namespace origo::viewer
{
    namespace
    {
        glm::mat4 Translate(glm::vec3 translation)
        {
            auto transform = glm::mat4(1.0f);
            transform[3] = glm::vec4(translation, 1.0f);
            return transform;
        }
    }

    ViewerScene::ViewerScene(render::RenderScene scene, std::array<SceneInstance, 2> instances,
                             render::GeometryId geometry,
                             std::array<render::MaterialId, 2> materials)
        : m_Scene(std::move(scene)), m_Instances(instances), m_Geometry(geometry),
          m_Materials(materials)
    {
    }

    ViewerScene ViewerScene::Create()
    {
        return Create(false);
    }

    ViewerScene ViewerScene::CreateRasterFixture()
    {
        return Create(true);
    }

    ViewerScene ViewerScene::Create(bool withGeometry)
    {
        auto scene = Take(render::RenderScene::Create({2, 1, 2, 4}));
        const auto red = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto green = Take(scene.CreateMaterial({{0, 1, 0, 1}}));
        const std::array sections{render::GeometrySection{0, 1, red},
                                  render::GeometrySection{1, 1, green}};
        constexpr std::array<glm::vec3, 4> positions{
            {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}}};
        constexpr std::array<uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
        const auto geometry =
            withGeometry ? Take(scene.CreateGeometry({4, 2, {-1, -1, 0}, {1, 1, 0}, sections},
                                                     {positions, indices}))
                         : Take(scene.CreateGeometry({4, 2, {0, 0, 0}, {1, 1, 0}, sections}));
        constexpr glm::vec3 left{-2, 0, 0};
        constexpr glm::vec3 right{2, 0, 0};
        const auto leftId = Take(scene.CreateInstance({geometry, Translate(left)}));
        const auto rightId = Take(scene.CreateInstance({geometry, Translate(right)}));
        return {std::move(scene),
                {SceneInstance{InstanceKey::Left, "left", leftId, left},
                 SceneInstance{InstanceKey::Right, "right", rightId, right}},
                geometry,
                {red, green}};
    }

    const SceneInstance& ViewerScene::GetSelected() const
    {
        return GetInstance(m_Selected);
    }

    size_t ViewerScene::FindInstanceIndex(InstanceKey key) const
    {
        const auto found = std::ranges::find(m_Instances, key, &SceneInstance::key);
        return static_cast<size_t>(found - m_Instances.begin());
    }

    const SceneInstance& ViewerScene::GetInstance(InstanceKey key) const
    {
        return m_Instances.at(FindInstanceIndex(key));
    }

    const SceneInstance* ViewerScene::FindInstance(render::InstanceId id) const
    {
        const auto found = std::ranges::find(m_Instances, id, &SceneInstance::id);
        return found == m_Instances.end() ? nullptr : &*found;
    }

    std::string_view ViewerScene::GetInstanceName(render::InstanceId id) const
    {
        const auto* instance = FindInstance(id);
        return instance ? instance->name : "unknown";
    }

    std::optional<render::SceneError> ViewerScene::SetSelectedTranslation(glm::vec3 translation)
    {
        auto& instance = m_Instances.at(FindInstanceIndex(m_Selected));
        if (auto error = m_Scene.SetTransform(instance.id, Translate(translation)))
        {
            return error;
        }
        instance.translation = translation;
        return {};
    }

    std::optional<render::SceneError> ViewerScene::SetSelectedRasterEnabled(bool enabled)
    {
        auto& instance = m_Instances.at(FindInstanceIndex(m_Selected));
        if (auto error = m_Scene.SetRasterEnabled(instance.id, enabled))
        {
            return error;
        }
        instance.rasterEnabled = enabled;
        return {};
    }

    std::optional<render::SceneError>
    ViewerScene::SetSelectedMaterialOverride(uint32_t section,
                                             std::optional<render::MaterialId> material)
    {
        auto& instance = m_Instances.at(FindInstanceIndex(m_Selected));
        if (auto error = m_Scene.SetMaterialOverride(instance.id, section, material))
        {
            return error;
        }
        instance.overrides.at(section) = material;
        return {};
    }

    std::array<render::SceneProbeRequest, 4> ViewerScene::GetProbeRequests() const
    {
        const auto left = GetInstance(InstanceKey::Left).id;
        const auto right = GetInstance(InstanceKey::Right).id;
        return {{{left, 0}, {left, 1}, {right, 0}, {right, 1}}};
    }
}
