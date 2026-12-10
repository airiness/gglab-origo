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

    void OrbitCamera::Orbit(glm::vec2 deltaPixels)
    {
        m_Yaw = std::remainder(m_Yaw - deltaPixels.x * kOrbitRadiansPerPixel,
                               2.0f * std::numbers::pi_v<float>);
        m_Pitch = std::clamp(m_Pitch + deltaPixels.y * kOrbitRadiansPerPixel, -kMaxPitchRadians,
                             kMaxPitchRadians);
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
        const float metersPerPixel =
            2.0f * m_Distance * std::tan(kFovRadians * 0.5f) / static_cast<float>(viewportHeight);
        m_Target += (-right * deltaPixels.x + up * deltaPixels.y) * metersPerPixel;
    }

    void OrbitCamera::Zoom(float detents)
    {
        m_Distance = std::clamp(m_Distance * std::exp(-0.15f * detents), 1.0f, 100.0f);
    }

    render::SceneViewDesc OrbitCamera::GetView(rhi::Extent2D extent) const
    {
        const float horizontal = std::cos(m_Pitch);
        const glm::vec3 offset{horizontal * std::sin(m_Yaw), std::sin(m_Pitch),
                               horizontal * std::cos(m_Yaw)};
        return {.worldToView = glm::lookAtRH(m_Target + m_Distance * offset, m_Target, {0, 1, 0}),
                .verticalFovRadians = kFovRadians,
                .extent = extent,
                .clearColor = {16.0f / 255, 24.0f / 255, 32.0f / 255, 1}};
    }
}
