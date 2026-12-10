#pragma once

#include <filesystem>

namespace origo::viewer
{
    [[nodiscard]] std::filesystem::path GetExecutableDirectory();
}
