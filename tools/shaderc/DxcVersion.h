#pragma once

#include <filesystem>
#include <string>

namespace origo::shaderc
{
    std::string ReadDxcVersion(const std::filesystem::path& compiler);
}
