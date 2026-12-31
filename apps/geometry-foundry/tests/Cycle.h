#pragma once

#include "Offscreen.h"

namespace origo::foundry::qualification
{
    using Clock = std::chrono::steady_clock;

    // One process, device and scene for the entire population, including every drain.
    void Run(rhi::Device& device, const render::SceneShaderArtifacts& shaders, const Json& plan,
             const fs::path& path, Clock::time_point launched);
}
