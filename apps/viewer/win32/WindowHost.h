#pragma once

#include <origo/platform/Win32Window.h>
#include <origo/render/SceneShaderArtifacts.h>
#include <origo/rhi/Surface.h>

#include <filesystem>
#include <optional>

namespace origo::viewer
{
    struct WindowOptions
    {
        bool diagnostics = false;
        bool courtyard = false;
        std::optional<double> animationTime;
    };

    [[nodiscard]] std::unique_ptr<platform::Win32Window> CreateViewerWindow(bool background);
    void RunWindow(platform::Win32Window& window, rhi::Surface& surface, rhi::Device& device,
                   const render::SceneShaderArtifacts& sceneShaders,
                   const std::filesystem::path& imguiShader, const WindowOptions& options);
}
