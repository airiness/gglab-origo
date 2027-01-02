#include <origo/geometry/ProceduralGeometry.h>

#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

namespace origo::geometry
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
        constexpr uint64_t kMaxTriangles = std::numeric_limits<uint32_t>::max() / 3u;

        bool IsPositiveDimension(float value)
        {
            return std::isfinite(value) && value > 0;
        }

        std::optional<ProceduralGeometry> ReserveMesh(uint64_t vertexCount, uint64_t triangleCount)
        {
            // Match RenderScene's indexed draw and 32-bit GPU byte-address limits.
            constexpr uint64_t kAddressableBytes = uint64_t{1} << 32;
            constexpr uint64_t kVertexBytes = 2 * 3 * sizeof(float);
            if (triangleCount > kMaxTriangles || vertexCount > kAddressableBytes / kVertexBytes)
            {
                return std::nullopt;
            }
            const uint64_t indexCount = triangleCount * 3;
            ProceduralGeometry mesh;
            if (vertexCount * kVertexBytes + indexCount * sizeof(uint32_t) > kAddressableBytes ||
                vertexCount > mesh.positions.max_size() || vertexCount > mesh.normals.max_size() ||
                indexCount > mesh.triangleIndices.max_size())
            {
                return std::nullopt;
            }
            mesh.positions.reserve(static_cast<size_t>(vertexCount));
            mesh.normals.reserve(static_cast<size_t>(vertexCount));
            mesh.triangleIndices.reserve(static_cast<size_t>(indexCount));
            return mesh;
        }

        glm::dvec2 CircleDirection(uint32_t segment, uint32_t segmentCount)
        {
            const double angle = 2.0 * std::numbers::pi * segment / segmentCount;
            return {std::cos(angle), std::sin(angle)};
        }

        void AppendVertex(ProceduralGeometry& mesh, glm::vec3 position, glm::vec3 normal)
        {
            mesh.positions.push_back(position);
            mesh.normals.push_back(normal);
        }

        void AppendBand(ProceduralGeometry& mesh, uint32_t firstRing, uint32_t secondRing,
                        uint32_t segments)
        {
            for (uint32_t segment = 0; segment < segments; ++segment)
            {
                const uint32_t next = (segment + 1) % segments;
                mesh.triangleIndices.insert(mesh.triangleIndices.end(),
                                            {firstRing + segment, secondRing + segment,
                                             secondRing + next, firstRing + segment,
                                             secondRing + next, firstRing + next});
            }
        }

        std::optional<ProceduralGeometry> FinishMesh(ProceduralGeometry mesh)
        {
            // Extreme valid dimensions or subdivisions can collapse a triangle after rounding
            // its positions to FP32. Use FP64 for the test so very small areas do not underflow.
            for (size_t i = 0; i < mesh.triangleIndices.size(); i += 3)
            {
                const glm::dvec3 a(mesh.positions[mesh.triangleIndices[i]]);
                const glm::dvec3 b(mesh.positions[mesh.triangleIndices[i + 1]]);
                const glm::dvec3 c(mesh.positions[mesh.triangleIndices[i + 2]]);
                if (glm::cross(b - a, c - a) == glm::dvec3(0))
                {
                    return std::nullopt;
                }
            }
            return mesh;
        }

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

    std::optional<ProceduralGeometry> MakeSphere(float radiusMeters, uint32_t longitudeSegments,
                                                 uint32_t latitudeSegments)
    {
        if (!IsPositiveDimension(radiusMeters) || longitudeSegments < 3 || latitudeSegments < 2)
        {
            return std::nullopt;
        }
        const uint32_t rings = latitudeSegments - 1;
        const uint64_t ringVertices = uint64_t{rings} * longitudeSegments;
        if (ringVertices > kMaxTriangles / 2)
        {
            return std::nullopt;
        }
        auto mesh = ReserveMesh(ringVertices + 2, 2 * ringVertices);
        if (!mesh)
        {
            return std::nullopt;
        }
        mesh->boundsMin = glm::vec3(-radiusMeters);
        mesh->boundsMax = glm::vec3(radiusMeters);
        AppendVertex(*mesh, {0, -radiusMeters, 0}, {0, -1, 0});
        for (uint32_t ring = 0; ring < rings; ++ring)
        {
            const double angle = std::numbers::pi * (ring + 1) / latitudeSegments;
            const double radial = std::sin(angle);
            const double y = -std::cos(angle);
            for (uint32_t segment = 0; segment < longitudeSegments; ++segment)
            {
                const auto direction = CircleDirection(segment, longitudeSegments);
                const glm::dvec3 normal{radial * direction.x, y, radial * direction.y};
                AppendVertex(*mesh, glm::vec3(normal * static_cast<double>(radiusMeters)),
                             glm::vec3(normal));
            }
        }
        const uint32_t north = static_cast<uint32_t>(mesh->positions.size());
        AppendVertex(*mesh, {0, radiusMeters, 0}, {0, 1, 0});
        const uint32_t firstRing = 1;
        const uint32_t lastRing = north - longitudeSegments;
        for (uint32_t segment = 0; segment < longitudeSegments; ++segment)
        {
            const uint32_t next = (segment + 1) % longitudeSegments;
            mesh->triangleIndices.insert(mesh->triangleIndices.end(),
                                         {0, firstRing + segment, firstRing + next,
                                          lastRing + segment, north, lastRing + next});
        }
        for (uint32_t ring = firstRing; ring < lastRing; ring += longitudeSegments)
        {
            AppendBand(*mesh, ring, ring + longitudeSegments, longitudeSegments);
        }
        mesh->sections.push_back({0, static_cast<uint32_t>(2 * ringVertices)});
        return FinishMesh(std::move(*mesh));
    }

    std::optional<ProceduralGeometry> MakeCylinder(float radiusMeters, float heightMeters,
                                                   uint32_t radialSegments)
    {
        const float halfHeight = heightMeters * 0.5f;
        if (!IsPositiveDimension(radiusMeters) || !IsPositiveDimension(halfHeight) ||
            radialSegments < 3)
        {
            return std::nullopt;
        }
        const uint64_t triangleCount = uint64_t{radialSegments} * 4;
        auto mesh = ReserveMesh(triangleCount + 2, triangleCount);
        if (!mesh)
        {
            return std::nullopt;
        }
        mesh->boundsMax = {radiusMeters, halfHeight, radiusMeters};
        mesh->boundsMin = -mesh->boundsMax;
        for (const float y : {-halfHeight, halfHeight})
        {
            for (uint32_t segment = 0; segment < radialSegments; ++segment)
            {
                const auto direction = CircleDirection(segment, radialSegments);
                AppendVertex(*mesh,
                             {static_cast<float>(direction.x * radiusMeters), y,
                              static_cast<float>(direction.y * radiusMeters)},
                             {static_cast<float>(direction.x), 0, static_cast<float>(direction.y)});
            }
        }
        AppendBand(*mesh, 0, radialSegments, radialSegments);
        mesh->sections.push_back({0, 2 * radialSegments});

        for (const bool top : {false, true})
        {
            const glm::vec3 normal{0, top ? 1.0f : -1.0f, 0};
            const uint32_t sideRing = top ? radialSegments : 0;
            const uint32_t center = static_cast<uint32_t>(mesh->positions.size());
            const uint32_t rim = center + 1;
            AppendVertex(*mesh, {0, normal.y * halfHeight, 0}, normal);
            // Duplicate only the cap rims, preserving the crease with exact shared positions.
            for (uint32_t segment = 0; segment < radialSegments; ++segment)
            {
                AppendVertex(*mesh, mesh->positions[sideRing + segment], normal);
            }
            mesh->sections.push_back(
                {static_cast<uint32_t>(mesh->triangleIndices.size() / 3), radialSegments});
            for (uint32_t segment = 0; segment < radialSegments; ++segment)
            {
                const uint32_t current = rim + segment;
                const uint32_t next = rim + (segment + 1) % radialSegments;
                mesh->triangleIndices.insert(mesh->triangleIndices.end(),
                                             {center, top ? next : current, top ? current : next});
            }
        }
        return FinishMesh(std::move(*mesh));
    }

    std::optional<ProceduralGeometry> MakeTorus(float majorRadiusMeters, float tubeRadiusMeters,
                                                uint32_t majorSegments, uint32_t tubeSegments)
    {
        if (!IsPositiveDimension(majorRadiusMeters) || !IsPositiveDimension(tubeRadiusMeters) ||
            majorSegments < 3 || tubeSegments < 3)
        {
            return std::nullopt;
        }
        const float outerRadius = majorRadiusMeters + tubeRadiusMeters;
        const float innerRadius = majorRadiusMeters - tubeRadiusMeters;
        if (!std::isfinite(outerRadius) || outerRadius <= majorRadiusMeters || innerRadius <= 0 ||
            innerRadius >= majorRadiusMeters)
        {
            return std::nullopt;
        }
        const uint64_t vertexCount = uint64_t{majorSegments} * tubeSegments;
        if (vertexCount > kMaxTriangles / 2)
        {
            return std::nullopt;
        }
        auto mesh = ReserveMesh(vertexCount, 2 * vertexCount);
        if (!mesh)
        {
            return std::nullopt;
        }
        mesh->boundsMax = {outerRadius, tubeRadiusMeters, outerRadius};
        mesh->boundsMin = -mesh->boundsMax;
        for (uint32_t major = 0; major < majorSegments; ++major)
        {
            const auto direction = CircleDirection(major, majorSegments);
            for (uint32_t tube = 0; tube < tubeSegments; ++tube)
            {
                const auto section = CircleDirection(tube, tubeSegments);
                const double radial = majorRadiusMeters + tubeRadiusMeters * section.x;
                const glm::dvec3 position{radial * direction.x, tubeRadiusMeters * section.y,
                                          radial * direction.y};
                const glm::dvec3 normal{section.x * direction.x, section.y,
                                        section.x * direction.y};
                AppendVertex(*mesh, glm::vec3(position), glm::vec3(normal));
            }
        }
        for (uint32_t major = 0; major < majorSegments; ++major)
        {
            const uint32_t next = (major + 1) % majorSegments;
            // Reverse the band order: the outward cross product is tube tangent × major tangent.
            AppendBand(*mesh, next * tubeSegments, major * tubeSegments, tubeSegments);
        }
        mesh->sections.push_back({0, static_cast<uint32_t>(2 * vertexCount)});
        return FinishMesh(std::move(*mesh));
    }
}
