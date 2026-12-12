#pragma once

#include <optional>
#include <string>

namespace origo::platform
{
    // Reads the fixed file version as four decimal components. An unavailable version yields
    // std::nullopt; the caller chooses how to report it.
    [[nodiscard]] std::optional<std::string> ReadWin32FileVersion(const wchar_t* path);
}
