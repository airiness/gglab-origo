#pragma once

namespace origo::app
{
    enum class RunMode
    {
        CommandLine,
        WindowOnly
    };

    // Closing one window and consuming a thread quit are different decisions. Keep the
    // latter even if cleanup changes the exit code.
    struct RunResult
    {
        int exitCode;
        bool threadQuit;
    };
}
