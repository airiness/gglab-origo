#include "OrbitCamera.h"

#include <glm/ext/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace origo::viewer
{
    namespace
    {
        constexpr float kFovRadians = glm::radians(55.0f);
        constexpr float kOrbitRadiansPerPixel = 0.006f;
        constexpr float kMaxPitchRadians = glm::radians(85.0f);
    }

    OrbitCamera OrbitCamera::ForCourtyard()
    {
        // Offset the optical center so the courtyard is visible beside the property panel.
        return OrbitCamera(Pose{{-4.0f, 0.6f, 0.0f}, 0.35f, 0.53f, 17.0f});
    }

    OrbitCamera OrbitCamera::ForCourtyardShot(CourtyardShot shot)
    {
        // The full client image is scene color, so center the courtyard instead of leaving room
        // for the interactive property panel.
        const glm::vec3 center{0, 0.6f, 0};
        return shot == CourtyardShot::Overview ? OrbitCamera(Pose{center, 0.35f, 0.53f, 17.0f})
                                               : OrbitCamera(Pose{center, -0.95f, 0.68f, 18.5f});
    }

    void OrbitCamera::Orbit(glm::vec2 deltaPixels)
    {
        m_Pose.yaw = std::remainder(m_Pose.yaw - deltaPixels.x * kOrbitRadiansPerPixel,
                                    2.0f * std::numbers::pi_v<float>);
        m_Pose.pitch = std::clamp(m_Pose.pitch + deltaPixels.y * kOrbitRadiansPerPixel,
                                  -kMaxPitchRadians, kMaxPitchRadians);
    }

    void OrbitCamera::Pan(glm::vec2 deltaPixels, uint32_t viewportHeight)
    {
        if (!viewportHeight)
        {
            return;
        }
        const auto view = GetView({}).worldToView;
        const glm::vec3 right{view[0][0], view[1][0], view[2][0]};
        const glm::vec3 up{view[0][1], view[1][1], view[2][1]};
        const float metersPerPixel = 2.0f * m_Pose.distance * std::tan(kFovRadians * 0.5f) /
                                     static_cast<float>(viewportHeight);
        m_Pose.target += (-right * deltaPixels.x + up * deltaPixels.y) * metersPerPixel;
    }

    void OrbitCamera::Zoom(float detents)
    {
        m_Pose.distance = std::clamp(m_Pose.distance * std::exp(-0.15f * detents), 1.0f, 100.0f);
    }

    render::SceneViewDesc OrbitCamera::GetView(rhi::Extent2D extent) const
    {
        const float horizontal = std::cos(m_Pose.pitch);
        const glm::vec3 offset{horizontal * std::sin(m_Pose.yaw), std::sin(m_Pose.pitch),
                               horizontal * std::cos(m_Pose.yaw)};
        return {.worldToView = glm::lookAtRH(m_Pose.target + m_Pose.distance * offset,
                                             m_Pose.target, {0, 1, 0}),
                .verticalFovRadians = kFovRadians,
                .extent = extent,
                .clearColor = {16.0f / 255, 24.0f / 255, 32.0f / 255, 1}};
    }
}
