#pragma once

#include <filesystem>
#include <string_view>

namespace origo::shaderc
{
    void WriteFile(const std::filesystem::path& path, std::string_view contents);
    void DumpContainer(const std::filesystem::path& path, const std::filesystem::path& extractDir);
}
