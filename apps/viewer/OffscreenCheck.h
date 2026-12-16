#pragma once

#include "CourtyardShot.h"
#include "ViewerWork.h"

#include <origo/render/SceneSession.h>

#include <filesystem>

namespace origo::rhi
{
    class Device;
}

namespace origo::viewer
{
    void RunOffscreenCheck(rhi::Device& device, const render::SceneShaderArtifacts& shaders);
    void RunWorldCheck(rhi::Device& device, const render::SceneShaderArtifacts& shaders);
    void CheckCourtyardCapacity(rhi::Device& device, const render::SceneShaderArtifacts& shaders);
    void CaptureCourtyard(rhi::Device& device, const render::SceneShaderArtifacts& shaders,
                          CourtyardShot shot, const std::filesystem::path& image,
                          const WorkOptions& options);
}
