#include "DxcVersion.h"

#include <cstddef>
#include <stdexcept>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace origo::shaderc
{
    std::string ReadDxcVersion(const std::filesystem::path& compiler)
    {
        DWORD ignored = 0;
        const DWORD size = GetFileVersionInfoSizeW(compiler.c_str(), &ignored);
        std::vector<std::byte> version(size);
        void* fixedInfo = nullptr;
        UINT length = 0;
        if (size == 0 || !GetFileVersionInfoW(compiler.c_str(), 0, size, version.data()) ||
            !VerQueryValueW(version.data(), L"\\", &fixedInfo, &length) ||
            length < sizeof(VS_FIXEDFILEINFO))
        {
            throw std::runtime_error("Cannot read the loaded DXC compiler version");
        }
        const auto& info = *static_cast<const VS_FIXEDFILEINFO*>(fixedInfo);
        return std::to_string(HIWORD(info.dwFileVersionMS)) + "." +
               std::to_string(LOWORD(info.dwFileVersionMS)) + "." +
               std::to_string(HIWORD(info.dwFileVersionLS)) + "." +
               std::to_string(LOWORD(info.dwFileVersionLS));
    }
}
