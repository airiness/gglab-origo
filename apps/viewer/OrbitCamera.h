#pragma once

#include <origo/render/SceneView.h>

namespace origo::viewer
{
    class OrbitCamera
    {
    public:
        void Orbit(glm::vec2 deltaPixels);
        void Pan(glm::vec2 deltaPixels, uint32_t viewportHeight);
        void Zoom(float detents);
        void Reset() { *this = OrbitCamera{}; }

        [[nodiscard]] render::SceneViewDesc GetView(rhi::Extent2D extent) const;

    private:
        glm::vec3 m_Target{-2.0f, 0.0f, 0.0f};
        float m_Yaw = 0.18f;
        float m_Pitch = 0.16f;
        float m_Distance = 13.0f;
    };
}
