#pragma once

#include <origo/render/SceneSession.h>

#include <filesystem>

namespace origo::render::test
{
    void CheckDetailedWork(rhi::Device& device, const SceneShaderArtifacts& shaders,
                           bool invalidConsumer, const std::filesystem::path& testShaders);
}
