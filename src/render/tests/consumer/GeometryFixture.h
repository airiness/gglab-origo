#pragma once

#include "ScenePublication.h"

#include <origo/render/RenderScene.h>

#include <array>

namespace origo::render::test
{
    inline constexpr uint32_t kCubeFaces = 6;
    inline constexpr uint32_t kFaceVertices = 4;
    inline constexpr uint32_t kFaceTriangles = 2;
    inline constexpr uint32_t kCubeVertices = kCubeFaces * kFaceVertices;
    inline constexpr uint32_t kCubeTriangles = kCubeFaces * kFaceTriangles;

    inline detail::GeometryData Cube()
    {
        detail::GeometryData data;
        data.positions = {{1, -1, 1},  {1, -1, -1},  {1, 1, -1},   {1, 1, 1},   {-1, -1, -1},
                          {-1, -1, 1}, {-1, 1, 1},   {-1, 1, -1},  {-1, 1, 1},  {1, 1, 1},
                          {1, 1, -1},  {-1, 1, -1},  {-1, -1, -1}, {1, -1, -1}, {1, -1, 1},
                          {-1, -1, 1}, {-1, -1, 1},  {1, -1, 1},   {1, 1, 1},   {-1, 1, 1},
                          {1, -1, -1}, {-1, -1, -1}, {-1, 1, -1},  {1, 1, -1}};
        const glm::vec3 normals[]{{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},
                                  {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
        uint32_t first = 0;
        for (auto normal : normals)
        {
            data.normals.insert(data.normals.end(), kFaceVertices, normal);
            data.triangleIndices.insert(data.triangleIndices.end(),
                                        {first, first + 1, first + 2, first, first + 2, first + 3});
            first += kFaceVertices;
        }
        return data;
    }

    inline std::array<GeometrySection, kCubeFaces> Faces(MaterialId material)
    {
        std::array<GeometrySection, kCubeFaces> faces{};
        for (uint32_t i = 0; i < faces.size(); ++i)
        {
            faces[i] = {kFaceTriangles * i, kFaceTriangles, material};
        }
        return faces;
    }
}
