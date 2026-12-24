#pragma once

#include <origo/render/SceneShaderArtifacts.h>
#include <origo/rhi/Device.h>

namespace origo::viewer::test
{
    void CheckBindingInputs(rhi::Device& device, const render::SceneShaderArtifacts& shaders);
}
