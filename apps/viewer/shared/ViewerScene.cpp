#include <origo/viewer/ViewerScene.h>

#include "SceneResult.h"

#include <origo/core/Require.h>
#include <origo/viewer/OrbitCamera.h>

#include <glm/ext/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

namespace origo::viewer
{
    namespace
    {
        constexpr uint32_t kProbeBudget = 4;
        constexpr double kSpinPeriodSeconds = 16;

        glm::mat4 Translate(glm::vec3 translation)
        {
            auto transform = glm::mat4(1.0f);
            transform[3] = glm::vec4(translation, 1.0f);
            return transform;
        }
    }

    ViewerScene::ViewerScene(const char* name, render::RenderScene scene,
                             std::vector<SceneInstance> instances,
                             std::vector<SceneMaterial> materials, render::InstanceId selected,
                             std::optional<FixtureInstances> fixture)
        : m_Name(name), m_Scene(std::move(scene)), m_Instances(std::move(instances)),
          m_Materials(std::move(materials)), m_Selected(selected), m_Fixture(fixture)
    {
    }

    render::SceneViewRequest ViewerScene::MakeViewRequest(const OrbitCamera& camera,
                                                          rhi::Extent2D extent,
                                                          bool directionalLight) const
    {
        render::SceneViewRequest request{.view = camera.GetView(extent)};
        if (directionalLight && !IsFixture())
        {
            request.view.directionalLight = kCourtyardLight;
        }
        return request;
    }

    ViewerScene ViewerScene::CreateProbeFixture()
    {
        return CreateFixture(false);
    }

    ViewerScene ViewerScene::CreateRasterFixture()
    {
        return CreateFixture(true);
    }

    ViewerScene ViewerScene::CreateFixture(bool withGeometry)
    {
        auto scene = TakeScene(render::RenderScene::Create({2, 1, 2, kFixtureMapCapacity}));
        const auto red = TakeScene(scene.CreateMaterial({{1, 0, 0, 1}}));
        const auto green = TakeScene(scene.CreateMaterial({{0, 1, 0, 1}}));
        const std::array sections{render::GeometrySection{0, 1, red},
                                  render::GeometrySection{1, 1, green}};
        constexpr std::array<glm::vec3, 4> positions{
            {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}}};
        constexpr std::array<uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
        const auto geometry =
            withGeometry ? TakeScene(scene.CreateGeometry({4, 2, {-1, -1, 0}, {1, 1, 0}, sections},
                                                          {positions, indices}))
                         : TakeScene(scene.CreateGeometry({4, 2, {0, 0, 0}, {1, 1, 0}, sections}));
        const auto left = Translate({-2, 0, 0});
        const auto right = Translate({2, 0, 0});
        const auto leftId = TakeScene(scene.CreateInstance({geometry, left}));
        const auto rightId = TakeScene(scene.CreateInstance({geometry, right}));
        return {"First World fixture",
                std::move(scene),
                {SceneInstance{leftId, geometry, "left", "Left", left, true, {{}, {}}},
                 SceneInstance{rightId, geometry, "right", "Right", right, true, {{}, {}}}},
                {{red, "Red"}, {green, "Green"}},
                leftId,
                FixtureInstances{leftId, rightId}};
    }

    const SceneInstance* ViewerScene::FindInstance(render::InstanceId id) const
    {
        const auto found = std::ranges::find(m_Instances, id, &SceneInstance::id);
        return found == m_Instances.end() ? nullptr : &*found;
    }

    const SceneInstance& ViewerScene::GetSelected() const
    {
        const auto* instance = FindInstance(m_Selected);
        core::Require(instance, "Viewer selection must name a live instance");
        return *instance;
    }

    SceneInstance& ViewerScene::EditInstance(render::InstanceId id)
    {
        const auto found = std::ranges::find(m_Instances, id, &SceneInstance::id);
        core::Require(found != m_Instances.end(), "Viewer edit must name a live instance");
        return *found;
    }

    std::optional<double> ViewerScene::GetAnimationPhaseSeconds() const
    {
        return m_Spin ? std::optional{m_Spin->phaseSeconds} : std::nullopt;
    }

    bool ViewerScene::IsAnimationSelectionPaused() const
    {
        return m_Spin && m_Selected == m_Spin->instance;
    }

    std::optional<render::SceneError> ViewerScene::SetAnimationTime(double seconds)
    {
        core::Require(m_Spin.has_value(), "This scene has no sculpture animation");
        core::Require(std::isfinite(seconds) && seconds >= 0,
                      "Animation time must be finite and nonnegative");
        const double phase = std::fmod(seconds, kSpinPeriodSeconds);
        auto& spin = *m_Spin;
        if (phase == spin.phaseSeconds)
        {
            return {};
        }
        auto& instance = EditInstance(spin.instance);
        const auto angle = static_cast<float>((2 * std::numbers::pi / kSpinPeriodSeconds) * phase);
        // Rotate the rest basis around the sculpture's vertical axis through its current center.
        auto transform = glm::rotate(glm::mat4(1), angle, glm::vec3(0, 1, 0)) * spin.restTransform;
        transform[3] = instance.transform[3];
        if (auto error = m_Scene.SetTransform(instance.id, transform))
        {
            return error;
        }
        instance.transform = transform;
        spin.phaseSeconds = phase;
        return {};
    }

    std::optional<render::SceneError> ViewerScene::AdvanceAnimation(double elapsedSeconds)
    {
        if (!m_Spin || IsAnimationSelectionPaused())
        {
            return {};
        }
        core::Require(std::isfinite(elapsedSeconds) && elapsedSeconds >= 0,
                      "Animation step must be finite and nonnegative");
        return SetAnimationTime(m_Spin->phaseSeconds +
                                std::fmod(elapsedSeconds, kSpinPeriodSeconds));
    }

    bool ViewerScene::Select(render::InstanceId id)
    {
        if (!FindInstance(id))
        {
            return false;
        }
        m_Selected = id;
        return true;
    }

    std::string_view ViewerScene::GetInstanceName(render::InstanceId id) const
    {
        const auto* instance = FindInstance(id);
        return instance ? instance->name : "unknown";
    }

    std::optional<render::SceneError> ViewerScene::SetSelectedTranslation(glm::vec3 translation)
    {
        auto& instance = EditInstance(m_Selected);
        auto transform = instance.transform;
        transform[3] = glm::vec4(translation, 1.0f);
        if (auto error = m_Scene.SetTransform(instance.id, transform))
        {
            return error;
        }
        instance.transform = transform;
        return {};
    }

    std::optional<render::SceneError> ViewerScene::SetSelectedRasterEnabled(bool enabled)
    {
        auto& instance = EditInstance(m_Selected);
        if (auto error = m_Scene.SetRasterEnabled(instance.id, enabled))
        {
            return error;
        }
        instance.rasterEnabled = enabled;
        return {};
    }

    std::optional<render::SceneError>
    ViewerScene::SetSelectedMaterialOverride(uint32_t section,
                                             std::optional<render::MaterialId> material,
                                             std::optional<render::SceneOverrideEdit>* accepted)
    {
        auto& instance = EditInstance(m_Selected);
        if (auto error = m_Scene.SetMaterialOverride(instance.id, section, material, accepted))
        {
            return error;
        }
        instance.overrides.at(section) = material;
        return {};
    }

    std::vector<render::SceneProbeRequest>
    ViewerScene::GetProbeRequests(std::optional<uint32_t> selectedSection) const
    {
        if (m_Fixture)
        {
            const auto [left, right] = *m_Fixture;
            return {{left, 0}, {left, 1}, {right, 0}, {right, 1}};
        }
        const auto& selected = GetSelected();
        const auto sections = static_cast<uint32_t>(selected.overrides.size());
        if (selectedSection && *selectedSection < sections)
        {
            return {{selected.id, *selectedSection}};
        }
        std::vector<render::SceneProbeRequest> probes;
        const uint32_t count = std::min(sections, kProbeBudget);
        probes.reserve(count);
        for (uint32_t section = 0; section < count; ++section)
        {
            probes.push_back({selected.id, section});
        }
        return probes;
    }
}
