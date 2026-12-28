#include <origo/geometry/ProceduralGeometry.h>

#include <origo/core/Require.h>
#include <origo/render/RenderScene.h>

#include <exception>
#include <iostream>
#include <utility>

namespace
{
    using namespace origo;

    void AddToScene(render::RenderScene& scene, const geometry::ProceduralGeometry& mesh,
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
        const auto plane = geometry::MakePlane(4, 6).value();
        const auto cube = geometry::MakeCube(4).value();
        const auto sphere = geometry::MakeSphere(2, 11, 7).value();
        const auto cylinder = geometry::MakeCylinder(2, 6, 11).value();
        const auto torus = geometry::MakeTorus(2, 0.5f, 13, 9).value();
        auto result = render::RenderScene::Create({5, 5, 1, 12});
        core::Require(std::holds_alternative<render::RenderScene>(result),
                      "Could not create scene");
        auto scene = std::get<render::RenderScene>(std::move(result));
        const auto material = scene.CreateMaterial({{1, 1, 1, 1}});
        core::Require(std::holds_alternative<render::MaterialId>(material),
                      "Could not create material");
        AddToScene(scene, plane, std::get<render::MaterialId>(material));
        AddToScene(scene, cube, std::get<render::MaterialId>(material));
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
