#pragma once

#include <filesystem>
#include <system_error>

namespace origo::sandbox
{
    [[nodiscard]] std::filesystem::path GetExecutableDirectory(std::error_code& error);
}
