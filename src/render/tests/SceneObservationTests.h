#pragma once

#include <origo/render/GeometryWorkTypes.h>
#include <origo/render/SceneShaderArtifacts.h>

#include <filesystem>
#include <optional>

namespace origo::render::test
{
    void CheckWorkError(const std::optional<GeometryWorkError>& error, GeometryWorkError expected);

    void CheckSceneObservations(const SceneShaderArtifacts& shaders,
                                const std::filesystem::path& testShaders);
}
