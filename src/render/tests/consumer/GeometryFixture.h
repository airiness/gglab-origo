#pragma once

#include "ScenePublication.h"

#include <origo/render/RenderScene.h>

#include <array>

namespace origo::render::test
{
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
            data.normals.insert(data.normals.end(), 4, normal);
            data.triangleIndices.insert(data.triangleIndices.end(),
                                        {first, first + 1, first + 2, first, first + 2, first + 3});
            first += 4;
        }
        return data;
    }

    inline std::array<GeometrySection, 6> Faces(MaterialId material)
    {
        std::array<GeometrySection, 6> faces{};
        for (uint32_t i = 0; i < faces.size(); ++i)
        {
            faces[i] = {2 * i, 2, material};
        }
        return faces;
    }
}
