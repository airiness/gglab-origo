#pragma once

#include <filesystem>
#include <string>

namespace origo::capture::detail
{
    inline std::string ToUtf8(const std::filesystem::path& path)
    {
        const auto text = path.u8string();
        return {text.begin(), text.end()};
    }
}
