#include <origo/platform/Win32FileVersion.h>

#include <cstddef>
#include <format>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace origo::platform
{
    std::optional<std::string> ReadWin32FileVersion(const wchar_t* path)
    {
        DWORD unused = 0;
        const DWORD size = GetFileVersionInfoSizeW(path, &unused);
        if (size == 0)
        {
            return std::nullopt;
        }
        std::vector<std::byte> versionInfo(size);
        void* fixed = nullptr;
        UINT fixedSize = 0;
        if (!GetFileVersionInfoW(path, 0, size, versionInfo.data()) ||
            !VerQueryValueW(versionInfo.data(), L"\\", &fixed, &fixedSize) ||
            fixedSize < sizeof(VS_FIXEDFILEINFO))
        {
            return std::nullopt;
        }
        const auto& version = *static_cast<const VS_FIXEDFILEINFO*>(fixed);
        return std::format("{}.{}.{}.{}", HIWORD(version.dwFileVersionMS),
                           LOWORD(version.dwFileVersionMS), HIWORD(version.dwFileVersionLS),
                           LOWORD(version.dwFileVersionLS));
    }
}
