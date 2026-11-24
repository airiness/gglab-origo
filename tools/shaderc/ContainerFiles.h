#pragma once

#include <cstddef>
#include <filesystem>
#include <string_view>
#include <vector>

namespace origo::shaderc
{
    std::vector<std::byte> ReadFile(const std::filesystem::path& path);
    void WriteFile(const std::filesystem::path& path, std::string_view contents);
    void DumpContainer(const std::filesystem::path& path, const std::filesystem::path& extractDir);
}
