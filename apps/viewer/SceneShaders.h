#pragma once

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

        static SceneShaders Load(const std::filesystem::path& directory);
        [[nodiscard]] render::SceneShaderArtifacts GetArtifacts() const
        {
            return {clear, scatter, probe};
        }
    };
}
