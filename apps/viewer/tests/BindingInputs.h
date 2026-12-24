#pragma once

#include <origo/render/SceneShaderArtifacts.h>
#include <origo/rhi/Device.h>

#include <filesystem>

namespace origo::viewer::test
{
    void CheckBindingInputs(rhi::Device& device, const render::SceneShaderArtifacts& shaders,
                            const std::filesystem::path& root);
}
