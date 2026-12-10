#pragma once

#include <origo/render/SceneShaderArtifacts.h>

namespace origo::rhi
{
    class Device;
}

namespace origo::viewer
{
    void RunOffscreenCheck(rhi::Device& device, const render::SceneShaderArtifacts& shaders);
    void RunWorldCheck(rhi::Device& device, const render::SceneShaderArtifacts& shaders);
}
