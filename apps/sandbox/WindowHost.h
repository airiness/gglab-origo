#pragma once

#include "ExitCode.h"

#include <origo/rhi/Swapchain.h>

#include <functional>

namespace origo::sandbox
{
    struct WindowOptions;

    // What the frame loop does after a script has run.
    enum class WindowLoopMode
    {
        Interactive,   // Present until the window is closed.
        ExitAfterCyan, // Exit once cyan is presented.
        Skip           // Shut down without entering the loop.
    };

    struct WindowScriptResult
    {
        ExitCode status;
        WindowLoopMode loopMode;
    };

    // The present queue and swapchain outlive the script. A script returns every image it
    // acquires, or leaves it for shutdown to report.
    struct WindowContext
    {
        rhi::Queue& queue;
        rhi::Swapchain& swapchain;
        rhi::Extent2D clientExtent;
    };

    // Runs once on the new swapchain, after the window is shown and before the frame loop.
    using WindowScript = std::function<WindowScriptResult(WindowContext& window)>;

    // Without a script the window runs interactively. A script runs unattended, so the window
    // does not take focus.
    ExitCode RunWindow(const WindowOptions& options, const WindowScript& script = {});
}
