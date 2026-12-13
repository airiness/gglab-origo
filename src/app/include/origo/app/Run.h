#pragma once

#include <string>

namespace origo::app
{
    enum class RunMode
    {
        CommandLine,
        WindowOnly
    };

    // Only owned values cross the lifetime boundary. An application error may be recoverable,
    // but a consumed thread quit or a failed shutdown must stop the dispatch loop.
    struct RunResult
    {
        int exitCode = 1;
        bool threadQuit = false;
        bool cleanupFailed = false;
        bool cancelled = false;
        std::string backend;
        std::string adapter;
        std::string stage = "arguments";
        std::string error;
    };
}
