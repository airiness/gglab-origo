#pragma once

#include <filesystem>
#include <string>

namespace origo::shaderc
{
    inline std::string ToUtf8(const std::filesystem::path& path)
    {
        const auto utf8 = path.generic_u8string();
        return {utf8.begin(), utf8.end()};
    }
}
