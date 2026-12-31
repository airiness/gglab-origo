#pragma once

#include <cstddef>
#include <optional>
#include <span>

namespace origo::render
{
    struct DetailedWorkShaders
    {
        std::span<const std::byte> clearFixed;
        std::span<const std::byte> buildFixed;
        std::span<const std::byte> clearChecks;
        std::span<const std::byte> consume;

        [[nodiscard]] bool Complete() const
        {
            return !clearFixed.empty() && !buildFixed.empty() && !clearChecks.empty() &&
                   !consume.empty();
        }
    };

    struct CompactWorkShaders
    {
        std::span<const std::byte> clear;
        std::span<const std::byte> append;
        std::span<const std::byte> finalize;
        std::optional<DetailedWorkShaders> detailed{};

        [[nodiscard]] bool Complete() const
        {
            return !clear.empty() && !append.empty() && !finalize.empty();
        }
    };

    struct SceneMeshShaders
    {
        std::span<const std::byte> clearGroups;
        std::span<const std::byte> expandGroups;
        std::span<const std::byte> finalizeDraw;
        std::span<const std::byte> visibility;
        std::span<const std::byte> resolve;

        [[nodiscard]] bool Complete() const
        {
            return !clearGroups.empty() && !expandGroups.empty() && !finalizeDraw.empty() &&
                   !visibility.empty() && !resolve.empty();
        }
    };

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
        // Detailed consumption extends a complete compact generator.
        std::optional<CompactWorkShaders> work{};
        // Requires raster and compact work, independently of Detailed inspection.
        std::optional<SceneMeshShaders> mesh{};
    };
}
