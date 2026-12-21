#pragma once

#include <array>
#include <cstdint>

namespace origo::render
{
    // The publication receipt and the scatter plan use the same table order.
    enum class SceneTable
    {
        Instance,
        Geometry,
        Material,
        MaterialMap
    };

    inline constexpr std::array kSceneTables{SceneTable::Instance, SceneTable::Geometry,
                                             SceneTable::Material, SceneTable::MaterialMap};
    using SceneUpdateCounts = std::array<uint64_t, kSceneTables.size()>;
}
