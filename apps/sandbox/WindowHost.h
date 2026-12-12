#pragma once

#include "ExitCode.h"

namespace origo::sandbox
{
    struct WindowOptions;

    ExitCode RunWindow(const WindowOptions& options, bool& threadQuit);
}
