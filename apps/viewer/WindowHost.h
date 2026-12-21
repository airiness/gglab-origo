#pragma once

#include "ViewOptions.h"

#include <origo/app/Run.h>
#include <origo/app/Window.h>
#include <origo/render/SceneSession.h>
#include <origo/rhi/Surface.h>

#include <filesystem>
#include <nlohmann/json_fwd.hpp>

namespace origo::viewer
{
    [[nodiscard]] app::WindowDesc DescribeViewerWindow(const ViewOptions& options);
    void RunWindow(app::Window& window, rhi::Surface& surface, rhi::Device& device,
                   const render::SceneShaderArtifacts& sceneShaders,
                   const std::filesystem::path& imguiShader, const ViewOptions& options,
                   const nlohmann::json& deviceInfo, app::RunResult& result);
}
