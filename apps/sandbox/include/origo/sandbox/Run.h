#pragma once

#include <origo/app/Run.h>

namespace origo::sandbox
{
    // Parse without opening a window or creating GPU objects. Empty means valid.
    [[nodiscard]] std::string ValidateWindow(int argc, const char* const* argv);

    // argv includes the program name. WindowOnly rejects all non-window actions before dispatch.
    [[nodiscard]] app::RunResult Run(int argc, const char* const* argv, app::RunMode mode);
}
