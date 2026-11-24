#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace origo::shaderc
{
    std::filesystem::path GetHostToolDirectory();
    void CheckCompilerLibrary(const std::filesystem::path& path, std::string_view component,
                              const char* entryPoint);
    void CheckDxcComponents(const std::filesystem::path& directory);
    std::string ReadDxcVersion(const std::filesystem::path& compiler);
}
