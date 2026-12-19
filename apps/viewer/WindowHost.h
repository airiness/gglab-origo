#pragma once

#include "CourtyardShot.h"
#include "ViewerWork.h"

#include <origo/app/Run.h>
#include <origo/app/Window.h>
#include <origo/render/SceneSession.h>
#include <origo/rhi/Surface.h>

#include <filesystem>
#include <optional>

namespace origo::viewer
{
    struct WindowOptions
    {
        bool diagnostics = false;
        bool courtyard = true;
        std::optional<double> animationTime;
        std::optional<CourtyardShot> shot;
        WorkOptions work;
        std::string_view profile;
    };

    [[nodiscard]] app::WindowDesc DescribeViewerWindow(const WindowOptions& options);
    void RunWindow(app::Window& window, rhi::Surface& surface, rhi::Device& device,
                   const render::SceneShaderArtifacts& sceneShaders,
                   const std::filesystem::path& imguiShader, const WindowOptions& options,
                   app::RunResult& result);
}
