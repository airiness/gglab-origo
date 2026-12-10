#pragma once

#include <origo/math/Math.h>

#include <cstdint>
#include <optional>
#include <vector>

namespace origo::viewer
{
    struct TriangleRange
    {
        uint32_t firstTriangle;
        uint32_t triangleCount;
    };

    struct ProceduralGeometry
    {
        std::vector<glm::vec3> positions;
        std::vector<uint32_t> triangleIndices;
        std::vector<glm::vec3> normals;
        std::vector<TriangleRange> sections;
        glm::vec3 boundsMin{0.0f};
        glm::vec3 boundsMax{0.0f};
    };

    // Plane is centered on the XZ plane and faces +Y. Cube is centered at the origin.
    [[nodiscard]] std::optional<ProceduralGeometry> MakePlane(float widthMeters, float depthMeters);
    [[nodiscard]] std::optional<ProceduralGeometry> MakeCube(float sideMeters);
}
