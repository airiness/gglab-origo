#include <origo/viewer/OrbitCamera.h>
#include <origo/viewer/ViewerScene.h>

#include <glm/ext/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace origo;
    using namespace origo::viewer;

    constexpr rhi::Extent2D kExtent{960, 720};
    constexpr glm::vec3 kCenter{0, 0.6f, 0};

    void Require(bool condition, const char* message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }

    void CheckLayout(const ViewerScene& scene)
    {
        struct Placement
        {
            std::string_view name;
            glm::vec3 position;
        };
        constexpr std::array expected{Placement{"paving", {0, 0, 0}},
                                      Placement{"ring-plinth", {0, 0.65f, -0.65f}},
                                      Placement{"standing-ring", {0, 2.68f, -0.65f}},
                                      Placement{"block-plinth", {-3.4f, 0.38f, -0.15f}},
                                      Placement{"amber-block", {-3.4f, 1.51f, -0.15f}},
                                      Placement{"orb-plinth", {3.25f, 0.52f, -1.2f}},
                                      Placement{"porcelain-orb", {3.25f, 1.88f, -1.2f}},
                                      Placement{"echo-block", {-1.9f, 0.392f, 2.15f}},
                                      Placement{"echo-orb", {2.55f, 0.6048f, 2.0f}}};
        const auto instances = scene.GetInstances();
        Require(instances.size() == expected.size(), "Unexpected courtyard size");
        for (const auto& item : expected)
        {
            Require(std::ranges::count_if(instances,
                                          [&](const auto& instance)
                                          {
                                              return instance.name == item.name &&
                                                     instance.GetTranslation() == item.position;
                                          }) == 1,
                    "Wrong courtyard placement");
        }
    }

    // Derive the world-space basis independently of the camera's look-at transform.
    void CheckPose(const ViewerScene& scene, const OrbitCamera& camera, const char* step,
                   glm::vec3 target, float yaw, float pitch, float distance)
    {
        const auto request = scene.MakeViewRequest(camera, kExtent);
        const auto& view = request.view;
        const auto pose = glm::inverse(view.worldToView);
        const glm::vec3 right{std::cos(yaw), 0, -std::sin(yaw)};
        const glm::vec3 back{std::sin(yaw) * std::cos(pitch), std::sin(pitch),
                             std::cos(yaw) * std::cos(pitch)};
        const auto eye = target + distance * back;
        const auto up = glm::cross(back, right);
        std::cout << step << " eye " << pose[3].x << ' ' << pose[3].y << ' ' << pose[3].z
                  << " right " << pose[0].x << ' ' << pose[0].y << ' ' << pose[0].z << " up "
                  << pose[1].x << ' ' << pose[1].y << ' ' << pose[1].z << '\n';
        constexpr float kTolerance = 0.0001f;
        Require(glm::length(glm::vec3(pose[3]) - eye) < kTolerance &&
                    glm::length(glm::vec3(pose[0]) - right) < kTolerance &&
                    glm::length(glm::vec3(pose[1]) - up) < kTolerance &&
                    glm::length(glm::vec3(pose[2]) - back) < kTolerance,
                step);
        Require(view.extent.width == kExtent.width && view.extent.height == kExtent.height &&
                    view.verticalFovRadians == glm::radians(55.0f) && view.directionalLight &&
                    !request.geometryWork && !request.includeGraphDiagnostics &&
                    request.probes.empty(),
                "Invalid direct view");
    }

    void CheckCamera()
    {
        auto scene = ViewerScene::CreateCourtyardForShot(CourtyardShot::Overview);
        auto camera = OrbitCamera::ForCourtyardShot(CourtyardShot::Overview);
        CheckLayout(scene);
        CheckPose(scene, camera, "overview", kCenter, 0.35f, 0.53f, 17);
        CheckPose(scene, OrbitCamera::ForCourtyardShot(CourtyardShot::Reverse), "reverse", kCenter,
                  -0.95f, 0.68f, 18.5f);
        Require(!scene.MakeViewRequest(camera, kExtent, false).view.directionalLight,
                "Unlit request gained a light");

        camera.Orbit({50, -20});
        CheckPose(scene, camera, "orbit", kCenter, 0.05f, 0.41f, 17);
        camera.Orbit({0, 500});
        CheckPose(scene, camera, "upper limit", kCenter, 0.05f, glm::radians(85.0f), 17);
        camera.Orbit({0, -500});
        CheckPose(scene, camera, "lower limit", kCenter, 0.05f, glm::radians(-85.0f), 17);

        camera.Reset();
        // One tenth of the displayed height moves the target by a tenth of the frustum.
        const float height = 34 * std::tan(glm::radians(27.5f));
        const glm::vec3 right{std::cos(0.35f), 0, -std::sin(0.35f)};
        const glm::vec3 up{-std::sin(0.35f) * std::sin(0.53f), std::cos(0.53f),
                           -std::cos(0.35f) * std::sin(0.53f)};
        const auto target = kCenter - 0.1f * height * right - 0.05f * height * up;
        camera.Pan({108, -54}, 1080);
        CheckPose(scene, camera, "pan", target, 0.35f, 0.53f, 17);
        camera.Zoom(2);
        Require(!scene.AdvanceAnimation(0.25), "Animation failed");
        const auto first = scene.MakeViewRequest(camera, kExtent);
        CheckPose(scene, camera, "zoom", target, 0.35f, 0.53f, 17 * std::exp(-0.3f));
        const auto next = scene.MakeViewRequest(camera, {1280, 720});
        Require(first.view.worldToView == next.view.worldToView && next.view.extent.width == 1280 &&
                    scene.GetAnimationPhaseSeconds() == 0.25,
                "Rebuilding a request replayed input");
        camera.Reset();
        CheckPose(scene, camera, "reset", kCenter, 0.35f, 0.53f, 17);
    }
}

int main()
{
    try
    {
        CheckCamera();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
