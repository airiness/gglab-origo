#pragma once

#include <origo/render/SceneShaderArtifacts.h>

#include <filesystem>

namespace origo::render::test
{
    void CheckSceneObservations(const SceneShaderArtifacts& shaders,
                                const std::filesystem::path& testShaders);
}
