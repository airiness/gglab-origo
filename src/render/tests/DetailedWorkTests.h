#pragma once

#include <origo/render/SceneSession.h>

namespace origo::render::test
{
    void CheckDetailedWork(rhi::Device& device, const SceneShaderArtifacts& shaders,
                           bool invalidConsumer);
}
