#pragma once

#include <origo/core/Require.h>
#include <origo/render/RenderScene.h>

#include <array>
#include <source_location>
#include <type_traits>
#include <utility>

namespace standalone
{
    namespace render = origo::render;
    using origo::core::Require;

    template <typename T, typename... Errors>
    T Take(std::variant<T, Errors...> result,
           std::source_location call = std::source_location::current())
    {
        if (result.index())
        {
            std::visit(
                [](const auto& error)
                {
                    if constexpr (requires { FormatError(error); })
                    {
                        throw std::runtime_error(FormatError(error));
                    }
                    else if constexpr (std::is_same_v<std::decay_t<decltype(error)>,
                                                      render::SceneError>)
                    {
                        throw std::runtime_error(std::string(error.operation) + " rejected " +
                                                 std::string(error.field));
                    }
                },
                result);
            throw std::runtime_error(std::string(call.function_name()) + " line " +
                                     std::to_string(call.line()) + " failed with error index " +
                                     std::to_string(result.index()));
        }
        return std::get<0>(std::move(result));
    }

    inline glm::mat4 Place(float x)
    {
        glm::mat4 transform{1.0f};
        transform[3] = {x, 0, -4, 1};
        return transform;
    }

    struct Squares
    {
        render::RenderScene scene = Take(render::RenderScene::Create({2, 1, 3, 4}));
        render::MaterialId red = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        render::MaterialId green = Take(scene.CreateMaterial({{0, 1, 0, 1}}));
        render::MaterialId blue = Take(scene.CreateMaterial({{0, 0, 1, 1}}));
        render::GeometryId mesh;
        render::InstanceId left;
        render::InstanceId right;

        Squares()
        {
            constexpr std::array<glm::vec3, 4> positions{
                {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}}};
            constexpr std::array<uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
            const std::array sections{render::GeometrySection{0, 1, red},
                                      render::GeometrySection{1, 1, green}};
            mesh = Take(scene.CreateGeometry({4, 2, {-1, -1, 0}, {1, 1, 0}, sections},
                                             {positions, indices}));
            left = Take(scene.CreateInstance({mesh, Place(-2)}));
            right = Take(scene.CreateInstance({mesh, Place(2)}));
            Require(!scene.SetMaterialOverride(right, 1, blue), "Cannot override Right");
        }
    };
}
