#pragma once

#include "ExitCode.h"

#include <origo/rhi/WindowDevice.h>

#include <functional>

namespace origo::sandbox
{
    struct WindowOptions;

    // What the frame loop does after a script has run.
    enum class WindowLoopMode
    {
        Interactive,   // Present until the window is closed.
        ExitAfterCyan, // Exit once cyan is presented and old swapchains are released.
        Skip           // Shut down without entering the loop.
    };

    struct WindowScriptResult
    {
        ExitCode status;
        WindowLoopMode loopMode;
    };

    // Runs once on the new device, after the window is shown and before the frame loop.
    using WindowScript = std::function<WindowScriptResult(rhi::WindowDevice& device,
                                                          rhi::WindowExtent clientExtent)>;

    // Without a script the window runs interactively. A script runs unattended, so the window
    // does not take focus.
    ExitCode RunWindow(const WindowOptions& options, const WindowScript& script = {});
}
