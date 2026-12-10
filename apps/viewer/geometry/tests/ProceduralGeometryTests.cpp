#include "ProceduralGeometry.h"

#include <origo/render/RenderScene.h>

#include <glm/geometric.hpp>

#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace
{
    using namespace origo;

    void Require(bool condition, const char* message)
    {
        if (!condition)
        {
            throw std::runtime_error(message);
        }
    }

    void CheckFaces(const viewer::ProceduralGeometry& mesh)
    {
        Require(mesh.positions.size() == mesh.normals.size(), "Every vertex must have a normal");
        Require(mesh.triangleIndices.size() % 3 == 0, "Incomplete triangle");
        uint32_t coveredTriangles = 0;
        for (const auto& section : mesh.sections)
        {
            Require(section.firstTriangle == coveredTriangles && section.triangleCount == 2,
                    "Each quad section must cover two consecutive triangles");
            coveredTriangles += section.triangleCount;
        }
        Require(coveredTriangles * 3 == mesh.triangleIndices.size(),
                "Sections must cover the index stream");

        for (std::size_t i = 0; i < mesh.triangleIndices.size(); i += 3)
        {
            const auto a = mesh.triangleIndices[i];
            const auto b = mesh.triangleIndices[i + 1];
            const auto c = mesh.triangleIndices[i + 2];
            Require(a < mesh.positions.size() && b < mesh.positions.size() &&
                        c < mesh.positions.size(),
                    "Triangle index out of bounds");
            const auto normal = mesh.normals[a];
            Require(mesh.normals[b] == normal && mesh.normals[c] == normal &&
                        glm::dot(normal, normal) == 1,
                    "Faces must use flat unit normals");
            const auto winding = glm::cross(mesh.positions[b] - mesh.positions[a],
                                            mesh.positions[c] - mesh.positions[a]);
            Require(glm::dot(winding, normal) > 0, "Face winding must follow its normal");
        }
    }

    void AddToScene(render::RenderScene& scene, const viewer::ProceduralGeometry& mesh,
                    render::MaterialId material)
    {
        std::vector<render::GeometrySection> sections;
        for (const auto& range : mesh.sections)
        {
            sections.push_back({range.firstTriangle, range.triangleCount, material});
        }
        const render::GeometryDesc desc{static_cast<uint32_t>(mesh.positions.size()),
                                        static_cast<uint32_t>(mesh.triangleIndices.size() / 3),
                                        mesh.boundsMin, mesh.boundsMax, sections};
        const auto geometry =
            scene.CreateGeometry(desc, {mesh.positions, mesh.triangleIndices, mesh.normals});
        Require(std::holds_alternative<render::GeometryId>(geometry),
                "Generated geometry must pass RenderScene validation");
        const auto instance = scene.CreateInstance({std::get<render::GeometryId>(geometry)});
        Require(std::holds_alternative<render::InstanceId>(instance),
                "Generated geometry must be usable by a RenderScene instance");
    }
}

int main()
{
    try
    {
        for (const float invalid :
             {0.0f, -1.0f, std::numeric_limits<float>::denorm_min(),
              std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
        {
            Require(!viewer::MakePlane(invalid, 2) && !viewer::MakePlane(2, invalid) &&
                        !viewer::MakeCube(invalid),
                    "A dimension must be positive, finite, and have a representable half extent");
        }
        const auto plane = viewer::MakePlane(4, 6);
        Require(plane && plane->positions.size() == 4 && plane->triangleIndices.size() == 6 &&
                    plane->sections.size() == 1 && plane->boundsMin == glm::vec3(-2, 0, -3) &&
                    plane->boundsMax == glm::vec3(2, 0, 3),
                "Plane counts or bounds are incorrect");
        CheckFaces(*plane);
        for (std::size_t vertex = 0; vertex < plane->positions.size(); ++vertex)
        {
            const auto position = plane->positions[vertex];
            Require(glm::abs(position) == glm::vec3(2, 0, 3) &&
                        plane->normals[vertex] == glm::vec3(0, 1, 0),
                    "Plane must lie on XZ and face +Y");
        }

        const auto cube = viewer::MakeCube(4);
        Require(cube && cube->positions.size() == 24 && cube->triangleIndices.size() == 36 &&
                    cube->sections.size() == 6 && cube->boundsMin == glm::vec3(-2) &&
                    cube->boundsMax == glm::vec3(2),
                "Cube counts or bounds are incorrect");
        CheckFaces(*cube);
        for (std::size_t vertex = 0; vertex < cube->positions.size(); ++vertex)
        {
            const auto position = cube->positions[vertex];
            const auto normal = cube->normals[vertex];
            Require(glm::abs(position) == glm::vec3(2) && glm::dot(normal, position) == 2 &&
                        std::ranges::count(cube->positions, position) == 3,
                    "Cube needs a separate outward normal for each incident face at a corner");
        }
        for (const glm::vec3 axis : {glm::vec3(1, 0, 0), glm::vec3(0, 1, 0), glm::vec3(0, 0, 1)})
        {
            Require(std::ranges::count(cube->normals, axis) == 4 &&
                        std::ranges::count(cube->normals, -axis) == 4,
                    "Cube must contain all six face normals");
        }

        auto result = render::RenderScene::Create({2, 2, 1, 7});
        Require(std::holds_alternative<render::RenderScene>(result), "Could not create scene");
        auto scene = std::get<render::RenderScene>(std::move(result));
        const auto material = scene.CreateMaterial({{1, 1, 1, 1}});
        Require(std::holds_alternative<render::MaterialId>(material), "Could not create material");
        AddToScene(scene, *plane, std::get<render::MaterialId>(material));
        AddToScene(scene, *cube, std::get<render::MaterialId>(material));
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
