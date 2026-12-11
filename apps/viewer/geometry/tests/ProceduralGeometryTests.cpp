#include "ProceduralGeometry.h"

#include <origo/core/Require.h>
#include <origo/render/RenderScene.h>

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <exception>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <span>
#include <utility>

namespace
{
    using namespace origo;

    void CheckFaces(const viewer::ProceduralGeometry& mesh)
    {
        core::Require(mesh.positions.size() == mesh.normals.size(),
                      "Every vertex must have a normal");
        core::Require(mesh.triangleIndices.size() % 3 == 0, "Incomplete triangle");
        uint32_t coveredTriangles = 0;
        for (const auto& section : mesh.sections)
        {
            core::Require(section.firstTriangle == coveredTriangles && section.triangleCount == 2,
                          "Each quad section must cover two consecutive triangles");
            coveredTriangles += section.triangleCount;
        }
        core::Require(coveredTriangles * 3 == mesh.triangleIndices.size(),
                      "Sections must cover the index stream");

        for (std::size_t i = 0; i < mesh.triangleIndices.size(); i += 3)
        {
            const auto a = mesh.triangleIndices[i];
            const auto b = mesh.triangleIndices[i + 1];
            const auto c = mesh.triangleIndices[i + 2];
            core::Require(a < mesh.positions.size() && b < mesh.positions.size() &&
                              c < mesh.positions.size(),
                          "Triangle index out of bounds");
            const auto normal = mesh.normals[a];
            core::Require(mesh.normals[b] == normal && mesh.normals[c] == normal &&
                              glm::dot(normal, normal) == 1,
                          "Faces must use flat unit normals");
            const auto winding = glm::cross(mesh.positions[b] - mesh.positions[a],
                                            mesh.positions[c] - mesh.positions[a]);
            core::Require(glm::dot(winding, normal) > 0, "Face winding must follow its normal");
        }
    }

    void CheckClosedMesh(const viewer::ProceduralGeometry& mesh,
                         std::span<const uint32_t> welded = {})
    {
        core::Require(mesh.positions.size() == mesh.normals.size() &&
                          mesh.triangleIndices.size() % 3 == 0,
                      "Invalid vertex or index streams");
        uint32_t covered = 0;
        for (const auto& section : mesh.sections)
        {
            core::Require(section.firstTriangle == covered && section.triangleCount > 0,
                          "Sections must partition the triangle stream");
            covered += section.triangleCount;
        }
        core::Require(3 * covered == mesh.triangleIndices.size(), "Incomplete section coverage");
        for (size_t i = 0; i < mesh.positions.size(); ++i)
        {
            const auto p = mesh.positions[i];
            core::Require(math::IsFinite(p) && glm::all(glm::greaterThanEqual(p, mesh.boundsMin)) &&
                              glm::all(glm::lessThanEqual(p, mesh.boundsMax)),
                          "Position outside the declared bounds");
            core::Require(std::abs(glm::length(mesh.normals[i]) - 1.0f) < 1e-6f,
                          "Expected a finite unit normal");
        }

        struct EdgeUses
        {
            int count = 0;
            int direction = 0;
        };
        std::map<std::pair<uint32_t, uint32_t>, EdgeUses> edges;
        std::vector<bool> used(mesh.positions.size());
        for (size_t i = 0; i < mesh.triangleIndices.size(); i += 3)
        {
            const auto a = mesh.triangleIndices[i];
            const auto b = mesh.triangleIndices[i + 1];
            const auto c = mesh.triangleIndices[i + 2];
            core::Require(a < used.size() && b < used.size() && c < used.size(),
                          "Index out of range");
            used[a] = used[b] = used[c] = true;
            const auto winding = glm::cross(mesh.positions[b] - mesh.positions[a],
                                            mesh.positions[c] - mesh.positions[a]);
            core::Require(glm::dot(winding, mesh.normals[a] + mesh.normals[b] + mesh.normals[c]) >
                              0,
                          "Collapsed or inward-facing triangle");
            const auto vertex = [&](uint32_t index)
            { return welded.empty() ? index : welded[index]; };
            const auto insert = [&](uint32_t from, uint32_t to)
            {
                auto& edge = edges[std::minmax(from, to)];
                ++edge.count;
                edge.direction += from < to ? 1 : -1;
            };
            insert(vertex(a), vertex(b));
            insert(vertex(b), vertex(c));
            insert(vertex(c), vertex(a));
        }
        core::Require(std::ranges::all_of(used, [](bool value) { return value; }),
                      "Isolated vertex");
        core::Require(
            std::ranges::all_of(edges, [](const auto& edge)
                                { return edge.second.count == 2 && edge.second.direction == 0; }),
            "Open or inconsistent seam on a closed surface");
    }

    viewer::ProceduralGeometry CheckSphere(uint32_t longitude, uint32_t latitude)
    {
        auto mesh = viewer::MakeSphere(2, longitude, latitude);
        const auto ringVertices = longitude * (latitude - 1);
        core::Require(mesh && mesh->positions.size() == ringVertices + 2 &&
                          mesh->triangleIndices.size() == 6 * ringVertices &&
                          mesh->sections.size() == 1 && mesh->boundsMin == glm::vec3(-2) &&
                          mesh->boundsMax == glm::vec3(2),
                      "Sphere counts or bounds are incorrect");
        CheckClosedMesh(*mesh);
        for (const float y : {-2.0f, 2.0f})
        {
            core::Require(std::ranges::count(mesh->positions, glm::vec3(0, y, 0)) == 1,
                          "Each pole must be represented by one vertex");
        }
        for (size_t i = 0; i < mesh->positions.size(); ++i)
        {
            core::Require(glm::length(mesh->positions[i] - 2.0f * mesh->normals[i]) < 1e-6f,
                          "Sphere normals must point radially outward");
        }
        return std::move(*mesh);
    }

    viewer::ProceduralGeometry CheckCylinder(uint32_t segments)
    {
        auto mesh = viewer::MakeCylinder(2, 6, segments);
        core::Require(mesh && mesh->positions.size() == 4 * segments + 2 &&
                          mesh->triangleIndices.size() == 12 * segments &&
                          mesh->sections.size() == 3 && mesh->boundsMin == glm::vec3(-2, -3, -2) &&
                          mesh->boundsMax == glm::vec3(2, 3, 2),
                      "Cylinder counts or bounds are incorrect");
        std::vector<uint32_t> welded(mesh->positions.size());
        std::iota(welded.begin(), welded.end(), 0u);
        for (const uint32_t cap : {0u, 1u})
        {
            const auto first = (cap + 2) * segments + cap;
            const auto side = cap * segments;
            const glm::vec3 normal{0, cap ? 1.0f : -1.0f, 0};
            core::Require(mesh->positions[first] == 3.0f * normal && mesh->normals[first] == normal,
                          "Cap must have a center and a flat normal");
            for (uint32_t i = 0; i < segments; ++i)
            {
                const auto p = mesh->positions[side + i];
                const glm::vec3 radial{p.x * 0.5f, 0, p.z * 0.5f};
                const auto rim = first + 1 + i;
                core::Require(mesh->positions[rim] == p && mesh->normals[rim] == normal &&
                                  glm::length(mesh->normals[side + i] - radial) < 1e-6f,
                              "Cylinder cap needs a split rim with a flat normal");
                welded[rim] = side + i;
            }
            const auto& section = mesh->sections[cap + 1];
            const auto indices = std::span(mesh->triangleIndices)
                                     .subspan(3 * section.firstTriangle, 3 * section.triangleCount);
            core::Require(
                section.triangleCount == segments &&
                    std::ranges::all_of(indices, [&](uint32_t index)
                                        { return index >= first && index <= first + segments; }),
                "Cap section must use exclusively its own vertices");
        }
        core::Require(mesh->sections[0].triangleCount == 2 * segments &&
                          std::ranges::all_of(std::span(mesh->triangleIndices).first(6 * segments),
                                              [&](uint32_t index) { return index < 2 * segments; }),
                      "Cylinder side section must not use cap vertices");
        CheckClosedMesh(*mesh, welded);
        return std::move(*mesh);
    }

    viewer::ProceduralGeometry CheckTorus(uint32_t major, uint32_t tube)
    {
        auto mesh = viewer::MakeTorus(2, 0.5f, major, tube);
        core::Require(mesh && mesh->positions.size() == major * tube &&
                          mesh->triangleIndices.size() == 6 * major * tube &&
                          mesh->sections.size() == 1 &&
                          mesh->boundsMin == glm::vec3(-2.5f, -0.5f, -2.5f) &&
                          mesh->boundsMax == glm::vec3(2.5f, 0.5f, 2.5f),
                      "Torus counts or bounds are incorrect");
        CheckClosedMesh(*mesh);
        for (size_t i = 0; i < mesh->positions.size(); ++i)
        {
            const auto p = mesh->positions[i];
            const auto center = 2.0f * glm::normalize(glm::vec3(p.x, 0, p.z));
            core::Require(glm::length((p - center) - 0.5f * mesh->normals[i]) < 1e-6f,
                          "Torus normal must bend with the tube, including the inner surface");
        }
        return std::move(*mesh);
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
        core::Require(std::holds_alternative<render::GeometryId>(geometry),
                      "Generated geometry must pass RenderScene validation");
        const auto instance = scene.CreateInstance({std::get<render::GeometryId>(geometry)});
        core::Require(std::holds_alternative<render::InstanceId>(instance),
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
            core::Require(
                !viewer::MakePlane(invalid, 2) && !viewer::MakePlane(2, invalid) &&
                    !viewer::MakeCube(invalid),
                "A dimension must be positive, finite, and have a representable half extent");
        }
        const auto plane = viewer::MakePlane(4, 6);
        core::Require(plane && plane->positions.size() == 4 && plane->triangleIndices.size() == 6 &&
                          plane->sections.size() == 1 && plane->boundsMin == glm::vec3(-2, 0, -3) &&
                          plane->boundsMax == glm::vec3(2, 0, 3),
                      "Plane counts or bounds are incorrect");
        CheckFaces(*plane);
        for (std::size_t vertex = 0; vertex < plane->positions.size(); ++vertex)
        {
            const auto position = plane->positions[vertex];
            core::Require(glm::abs(position) == glm::vec3(2, 0, 3) &&
                              plane->normals[vertex] == glm::vec3(0, 1, 0),
                          "Plane must lie on XZ and face +Y");
        }

        const auto cube = viewer::MakeCube(4);
        core::Require(cube && cube->positions.size() == 24 && cube->triangleIndices.size() == 36 &&
                          cube->sections.size() == 6 && cube->boundsMin == glm::vec3(-2) &&
                          cube->boundsMax == glm::vec3(2),
                      "Cube counts or bounds are incorrect");
        CheckFaces(*cube);
        for (std::size_t vertex = 0; vertex < cube->positions.size(); ++vertex)
        {
            const auto position = cube->positions[vertex];
            const auto normal = cube->normals[vertex];
            core::Require(
                glm::abs(position) == glm::vec3(2) && glm::dot(normal, position) == 2 &&
                    std::ranges::count(cube->positions, position) == 3,
                "Cube needs a separate outward normal for each incident face at a corner");
        }
        for (const glm::vec3 axis : {glm::vec3(1, 0, 0), glm::vec3(0, 1, 0), glm::vec3(0, 0, 1)})
        {
            core::Require(std::ranges::count(cube->normals, axis) == 4 &&
                              std::ranges::count(cube->normals, -axis) == 4,
                          "Cube must contain all six face normals");
        }

        for (const float invalid : {0.0f, -1.0f, std::numeric_limits<float>::infinity(),
                                    std::numeric_limits<float>::quiet_NaN()})
        {
            core::Require(
                !viewer::MakeSphere(invalid, 3, 2) && !viewer::MakeCylinder(invalid, 1, 3) &&
                    !viewer::MakeCylinder(1, invalid, 3) && !viewer::MakeTorus(invalid, 1, 3, 3) &&
                    !viewer::MakeTorus(2, invalid, 3, 3),
                "Curved primitive dimensions must be positive and finite");
        }
        core::Require(!viewer::MakeSphere(1, 2, 4) && !viewer::MakeSphere(1, 4, 1) &&
                          !viewer::MakeCylinder(1, 1, 2) && !viewer::MakeTorus(2, 1, 2, 3) &&
                          !viewer::MakeTorus(2, 1, 3, 2),
                      "Degenerate subdivisions must be rejected");
        const float smallest = std::numeric_limits<float>::denorm_min();
        core::Require(!viewer::MakeSphere(smallest, 16, 12) &&
                          !viewer::MakeCylinder(smallest, 1, 16),
                      "Roundoff must not introduce collapsed triangles");
        constexpr auto kMax = std::numeric_limits<uint32_t>::max();
        core::Require(
            !viewer::MakeSphere(1, kMax, kMax) && !viewer::MakeSphere(1, 12000, 12000) &&
                !viewer::MakeCylinder(1, 1, kMax) && !viewer::MakeCylinder(1, 1, 100000000) &&
                !viewer::MakeTorus(2, 1, kMax, kMax) && !viewer::MakeTorus(2, 1, 12000, 12000),
            "Overflowing draw or GPU byte counts must fail before allocation");
        const float maxRadius = std::numeric_limits<float>::max();
        core::Require(!viewer::MakeTorus(1, 1, 3, 3) && !viewer::MakeTorus(1, 2, 3, 3) &&
                          !viewer::MakeTorus(maxRadius, maxRadius * 0.5f, 3, 3) &&
                          !viewer::MakeTorus(1, std::numeric_limits<float>::epsilon() / 4, 3, 3),
                      "Torus must have a representable tube thickness and a nonzero hole");

        const auto sphere = CheckSphere(11, 7);
        const auto cylinder = CheckCylinder(11);
        const auto torus = CheckTorus(13, 9);
        CheckSphere(3, 2);
        CheckCylinder(3);
        CheckTorus(3, 3);

        auto result = render::RenderScene::Create({5, 5, 1, 12});
        core::Require(std::holds_alternative<render::RenderScene>(result),
                      "Could not create scene");
        auto scene = std::get<render::RenderScene>(std::move(result));
        const auto material = scene.CreateMaterial({{1, 1, 1, 1}});
        core::Require(std::holds_alternative<render::MaterialId>(material),
                      "Could not create material");
        AddToScene(scene, *plane, std::get<render::MaterialId>(material));
        AddToScene(scene, *cube, std::get<render::MaterialId>(material));
        AddToScene(scene, sphere, std::get<render::MaterialId>(material));
        AddToScene(scene, cylinder, std::get<render::MaterialId>(material));
        AddToScene(scene, torus, std::get<render::MaterialId>(material));
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
