#pragma once

#include <origo/render/SceneShaderArtifacts.h>

#include <filesystem>

namespace origo::render::test
{
    void CheckFixedSettlement(const SceneShaderArtifacts& raster,
                              const SceneShaderArtifacts& compact,
                              const std::filesystem::path& directory);
    void CheckDetailedSettlement(const SceneShaderArtifacts& shaders);
}
