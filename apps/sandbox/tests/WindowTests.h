#pragma once

namespace origo::rhi
{
    class WindowDevice;
    struct WindowExtent;
}

namespace origo::sandbox
{
    struct WindowOptions;
}

namespace origo::sandbox::tests
{
    enum class WindowLoopMode
    {
        Interactive,
        ExitAfterCyan,
        Skip
    };

    struct WindowTestResult
    {
        int status;
        WindowLoopMode loopMode;
    };

    bool HasWindowTests(const WindowOptions& options);
    WindowTestResult RunWindowTests(rhi::WindowDevice& device, rhi::WindowExtent clientExtent,
                                    const WindowOptions& options);
}
