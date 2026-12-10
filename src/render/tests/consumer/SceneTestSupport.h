#pragma once

#include "RenderSceneImpl.h"

#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace origo::render::detail
{
    struct RenderSceneTestAccess
    {
        static const auto& Read(const RenderScene& scene) { return *scene.m_Impl; }
        static auto& Edit(RenderScene& scene) { return *scene.m_Impl; }
    };
}

namespace origo::render::test
{
    inline void Require(bool condition, std::string_view message)
    {
        if (!condition)
        {
            throw std::runtime_error(std::string(message));
        }
    }

    template <typename T> T Take(std::variant<T, SceneError> result, std::string_view message)
    {
        Require(std::holds_alternative<T>(result), message);
        return std::get<T>(std::move(result));
    }

    inline GeometryId MakeGeometry(RenderScene& scene, std::initializer_list<MaterialId> materials)
    {
        std::vector<GeometrySection> sections;
        for (MaterialId material : materials)
        {
            sections.push_back({static_cast<uint32_t>(sections.size()), 1, material});
        }
        return Take(scene.CreateGeometry({.vertexCount = 3,
                                          .triangleCount = static_cast<uint32_t>(sections.size()),
                                          .boundsMax = {1, 1, 0},
                                          .sections = sections}),
                    "Geometry creation failed");
    }

    inline InstanceId MakeInstance(RenderScene& scene, GeometryId geometry)
    {
        return Take(scene.CreateInstance({.geometry = geometry}), "Instance creation failed");
    }

    void CheckFrozenEdits();
    void CheckGeometryData();
    void CheckRangeRetirement();
    void CheckSlotRetirement();
    void CheckSceneStoragePlan();
}
