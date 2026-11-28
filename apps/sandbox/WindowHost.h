#pragma once

#include "ExitCode.h"

#include <filesystem>

namespace origo::sandbox
{
    struct WindowOptions;

    ExitCode RunWindow(const WindowOptions& options, const std::filesystem::path& executable);
}
