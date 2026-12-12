#pragma once

#include <origo/app/Run.h>

namespace origo::sandbox
{
    // argv includes the program name. WindowOnly rejects all non-window actions before dispatch.
    [[nodiscard]] app::RunResult Run(int argc, const char* const* argv, app::RunMode mode);
}
