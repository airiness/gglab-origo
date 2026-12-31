#pragma once

#include <origo/viewer/CourtyardShot.h>

namespace origo::viewer
{
    class OrbitCamera
    {
    public:
        OrbitCamera() = default;
        [[nodiscard]] static OrbitCamera ForCourtyardShot(CourtyardShot shot,
                                                          glm::vec3 targetOffset = {});

        // Apply each resolved operation once. Positive X decreases yaw,
        // positive Y raises the eye. Pan uses the displayed image height in the same units
        // as the deltas. Positive zoom steps move toward the target.
        void Orbit(glm::vec2 deltaPixels);
        void Pan(glm::vec2 deltaPixels, uint32_t viewportHeight);
        void Zoom(float steps);
        void Reset() { m_Pose = m_Home; }

        [[nodiscard]] render::SceneViewDesc GetView(rhi::Extent2D extent) const;

    private:
        struct Pose
        {
            glm::vec3 target{-2.0f, 0.0f, 0.0f};
            float yaw = 0.18f;
            float pitch = 0.16f;
            float distance = 13.0f;
        };

        explicit OrbitCamera(Pose home) : m_Home(home), m_Pose(home) {}

        Pose m_Home;
        Pose m_Pose;
    };
}
