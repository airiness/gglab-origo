#pragma once

#include <origo/render/GeometryWorkTypes.h>
#include <origo/render/SceneShaderArtifacts.h>

#include <filesystem>
#include <vector>

namespace origo::viewer
{
    struct SceneShaders
    {
        std::vector<std::byte> clear;
        std::vector<std::byte> scatter;
        std::vector<std::byte> probe;
        std::vector<std::byte> geometry{};
        std::vector<std::byte> composite{};
        std::vector<std::byte> clearGeometry{};
        std::vector<std::byte> clearCompactWork{};
        std::vector<std::byte> appendWork{};
        std::vector<std::byte> finalizeWork{};
        std::vector<std::byte> clearFixed{};
        std::vector<std::byte> buildFixed{};
        std::vector<std::byte> clearChecks{};
        std::vector<std::byte> consume{};

        static SceneShaders Load(const std::filesystem::path& directory, bool includeView = false,
                                 std::optional<render::GeometryWorkInspection> inspection = {});
        [[nodiscard]] render::SceneShaderArtifacts GetArtifacts() const
        {
            render::SceneShaderArtifacts result{clear,    scatter,   probe,
                                                geometry, composite, clearGeometry};
            if (!clearCompactWork.empty() || !appendWork.empty() || !finalizeWork.empty())
            {
                result.work.emplace(clearCompactWork, appendWork, finalizeWork);
                if (!consume.empty())
                {
                    result.work->detailed.emplace(clearFixed, buildFixed, clearChecks, consume);
                }
            }
            return result;
        }
    };
}
