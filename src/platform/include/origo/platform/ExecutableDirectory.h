#pragma once

#include <filesystem>
#include <system_error>
#include <variant>

namespace origo::platform
{
    // Reports OS lookup failures as error codes for the caller to handle.
    [[nodiscard]] std::variant<std::filesystem::path, std::error_code> GetExecutableDirectory();
}
