#include "ExecutableDirectory.h"

#include <stdexcept>
#include <string>
#include <system_error>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace origo::viewer
{
    std::filesystem::path GetExecutableDirectory()
    {
        constexpr DWORD kMaxPathChars = 32'768;
        std::wstring path(kMaxPathChars, L'\0');
        const auto length = GetModuleFileNameW(nullptr, path.data(), kMaxPathChars);
        if (length == 0)
        {
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                    "locate Viewer executable");
        }
        if (length == kMaxPathChars)
        {
            throw std::runtime_error("Viewer executable path is too long");
        }
        path.resize(length);
        return std::filesystem::path(path).parent_path();
    }
}
