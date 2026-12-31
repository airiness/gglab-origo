#pragma once

#include "CourtyardShot.h"

#include <optional>

namespace origo::viewer
{
    // Client events identify pixels. Map their centers only after excluding UI input.
    [[nodiscard]] inline std::optional<glm::dvec2> SceneCoordinates(rhi::Scissor image,
                                                                    glm::vec2 pixel)
    {
        const auto local = glm::dvec2(pixel) + 0.5 - glm::dvec2(image.x, image.y);
        if (!(local.x >= 0 && local.y >= 0 && local.x < image.width && local.y < image.height))
        {
            return std::nullopt;
        }
        return local / glm::dvec2(image.width, image.height);
    }

    class OrbitCamera
    {
    public:
        OrbitCamera() = default;
        [[nodiscard]] static OrbitCamera ForCourtyard();
        [[nodiscard]] static OrbitCamera ForCourtyardShot(CourtyardShot shot);

        void Orbit(glm::vec2 deltaPixels);
        void Pan(glm::vec2 deltaPixels, uint32_t viewportHeight);
        void Zoom(float detents);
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
