#include "CompilerLibraries.h"

#include <origo/platform/Win32FileVersion.h>

#include <stdexcept>
#include <utility>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace origo::shaderc
{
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
        auto version = platform::ReadWin32FileVersion(compiler.c_str());
        if (!version)
        {
            throw std::runtime_error("Cannot read the loaded DXC compiler version");
        }
        return std::move(*version);
    }
}
