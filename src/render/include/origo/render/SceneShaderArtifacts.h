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
        // Provide this complete set for either geometry work mode.
        std::span<const std::byte> clearCompactWork{};
        std::span<const std::byte> appendWork{};
        std::span<const std::byte> finalizeWork{};
        // Detailed observations additionally require all four reference and consumer kernels.
        std::span<const std::byte> clearFixedWork{};
        std::span<const std::byte> buildFixedWork{};
        std::span<const std::byte> clearWorkChecks{};
        std::span<const std::byte> consumeWork{};
    };
}
