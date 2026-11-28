#include "CompilerLibraries.h"

#include <cstddef>
#include <stdexcept>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace origo::shaderc
{
    std::filesystem::path GetHostToolDirectory()
    {
        constexpr DWORD kMaxModulePathChars = 32'768;
        std::wstring path(kMaxModulePathChars, L'\0');
        const DWORD length =
            GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0 || length >= path.size())
        {
            throw std::runtime_error("Cannot locate the shaderc executable");
        }
        path.resize(length);
        return std::filesystem::path(path).parent_path();
    }

    void CheckCompilerLibrary(const std::filesystem::path& path, std::string_view component,
                              const char* entryPoint)
    {
        if (!std::filesystem::is_regular_file(path))
        {
            throw std::runtime_error("Required " + std::string(component) + " is missing");
        }
        const auto library =
            LoadLibraryExW(path.c_str(), nullptr,
                           LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!library)
        {
            const DWORD error = GetLastError();
            throw std::runtime_error("Cannot load required " + std::string(component) +
                                     " (Win32 error " + std::to_string(error) + ")");
        }
        const auto entry = GetProcAddress(library, entryPoint);
        FreeLibrary(library);
        if (!entry)
        {
            throw std::runtime_error(std::string(component) + " is missing entry point " +
                                     entryPoint);
        }
    }

    void CheckDxcComponents(const std::filesystem::path& directory)
    {
        if (!std::filesystem::is_regular_file(directory / "dxcompiler.dll"))
        {
            throw std::runtime_error("Required DXC component dxcompiler.dll is missing");
        }
        CheckCompilerLibrary(directory / "dxil.dll", "DXC component dxil.dll", "DxcCreateInstance");
    }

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
