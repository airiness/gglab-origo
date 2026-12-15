#pragma once

#include <cstddef>
#include <span>

namespace origo::render
{
    // Shader container bytes borrowed for the duration of pipeline creation.
    struct SceneShaderArtifacts
    {
        std::span<const std::byte> clear;
        std::span<const std::byte> scatter;
        std::span<const std::byte> probe;
        // Provide all three raster artifacts together, or none for metadata-only sessions.
        std::span<const std::byte> geometry{};
        std::span<const std::byte> composite{};
        std::span<const std::byte> clearGeometry{};
        // Optional set for raster sessions requesting geometry work statistics.
        std::span<const std::byte> clearCompactWork{};
        std::span<const std::byte> appendWork{};
        std::span<const std::byte> finalizeWork{};
    };
}
