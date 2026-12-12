#pragma once

#include "ExitCode.h"

#include <origo/app/Run.h>

namespace origo::sandbox
{
    struct WindowOptions;

    ExitCode RunWindow(const WindowOptions& options, app::RunResult& run);
}
