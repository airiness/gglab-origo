#include "ExecutableDirectory.h"

#include <string>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace origo::sandbox
{
    std::filesystem::path GetExecutableDirectory(std::error_code& error)
    {
        constexpr DWORD kMaxModulePathChars = 32'768;
        std::wstring path(kMaxModulePathChars, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), kMaxModulePathChars);
        if (length == 0)
        {
            error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
            return {};
        }
        if (length >= kMaxModulePathChars)
        {
            error = std::make_error_code(std::errc::filename_too_long);
            return {};
        }
        error.clear();
        path.resize(length);
        return std::filesystem::path(path).parent_path();
    }
}
