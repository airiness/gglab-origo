#include <origo/platform/ExecutableDirectory.h>

#include <string>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace origo::platform
{
    std::variant<std::filesystem::path, std::error_code> GetExecutableDirectory()
    {
        constexpr DWORD kMaxModulePathChars = 32'768;
        std::wstring path(kMaxModulePathChars, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), kMaxModulePathChars);
        if (length == 0)
        {
            return std::error_code(static_cast<int>(GetLastError()), std::system_category());
        }
        if (length >= kMaxModulePathChars)
        {
            return std::make_error_code(std::errc::filename_too_long);
        }
        path.resize(length);
        return std::filesystem::path(path).parent_path();
    }
}
