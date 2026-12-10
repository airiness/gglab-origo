#include "ProceduralGeometry.h"

#include <array>
#include <cmath>

namespace origo::viewer
{
    namespace
    {
        struct FaceAxes
        {
            glm::vec3 normal;
            glm::vec3 right;
            glm::vec3 up;
        };

        constexpr FaceAxes kTop{{0, 1, 0}, {1, 0, 0}, {0, 0, -1}};

        void AppendFace(ProceduralGeometry& geometry, const glm::vec3& center, const FaceAxes& axes,
                        float halfWidth, float halfHeight)
        {
            const auto right = axes.right * halfWidth;
            const auto up = axes.up * halfHeight;
            const auto vertex = static_cast<uint32_t>(geometry.positions.size());
            const auto triangle = static_cast<uint32_t>(geometry.triangleIndices.size() / 3);
            geometry.positions.insert(geometry.positions.end(),
                                      {center - right - up, center + right - up,
                                       center + right + up, center - right + up});
            geometry.triangleIndices.insert(
                geometry.triangleIndices.end(),
                {vertex, vertex + 1, vertex + 2, vertex, vertex + 2, vertex + 3});
            geometry.normals.insert(geometry.normals.end(), 4, axes.normal);
            geometry.sections.push_back({triangle, 2});
        }
    }

    std::optional<ProceduralGeometry> MakePlane(float widthMeters, float depthMeters)
    {
        const float halfWidth = widthMeters * 0.5f;
        const float halfDepth = depthMeters * 0.5f;
        if (!std::isfinite(halfWidth) || !std::isfinite(halfDepth) || halfWidth <= 0 ||
            halfDepth <= 0)
        {
            return std::nullopt;
        }
        ProceduralGeometry geometry;
        geometry.boundsMin = {-halfWidth, 0, -halfDepth};
        geometry.boundsMax = {halfWidth, 0, halfDepth};
        AppendFace(geometry, {0, 0, 0}, kTop, halfWidth, halfDepth);
        return geometry;
    }

    std::optional<ProceduralGeometry> MakeCube(float sideMeters)
    {
        const float halfSide = sideMeters * 0.5f;
        if (!std::isfinite(halfSide) || halfSide <= 0)
        {
            return std::nullopt;
        }
        constexpr std::array faces{
            FaceAxes{{1, 0, 0}, {0, 0, -1}, {0, 1, 0}},
            FaceAxes{{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
            kTop,
            FaceAxes{{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},
            FaceAxes{{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},
            FaceAxes{{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}},
        };
        ProceduralGeometry geometry;
        geometry.boundsMin = glm::vec3(-halfSide);
        geometry.boundsMax = glm::vec3(halfSide);
        for (const auto& face : faces)
        {
            AppendFace(geometry, face.normal * halfSide, face, halfSide, halfSide);
        }
        return geometry;
    }
}
