#pragma once

namespace origo::rhi::tests
{
    enum class ExitCode;
    struct WindowContext;

    enum class WindowCancelPoint
    {
        Acquired,
        Recorded
    };

    enum class WindowAfterCancel
    {
        Continue,
        Rebuild,
        Close
    };

    struct WindowCancelTest
    {
        WindowCancelPoint point;
        WindowAfterCancel after;
    };

    ExitCode RunWindowCancelTest(WindowContext& window, WindowCancelTest test);
}
