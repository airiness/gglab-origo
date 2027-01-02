#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <d3d12.h>

#include <bit>
#include <filesystem>
#include <iostream>
#include <string_view>

int main(int argc, char** argv)
{
    constexpr UINT kExpectedVersion = 619;
    static_assert(D3D12_SDK_VERSION == kExpectedVersion);
    const auto exe = GetModuleHandleW(nullptr);
    const auto version = std::bit_cast<const UINT*>(GetProcAddress(exe, "D3D12SDKVersion"));
    const auto path = std::bit_cast<const char* const*>(GetProcAddress(exe, "D3D12SDKPath"));
    if (!version || *version != kExpectedVersion || !path || !*path ||
        std::string_view(*path) != ".\\D3D12\\")
    {
        std::cerr << "Unexpected Agility SDK exports\n";
        return 1;
    }

    const std::filesystem::path directory(*path);
    if (argc != 2 || !std::filesystem::is_regular_file(directory / "D3D12Core.dll") ||
        std::filesystem::is_regular_file(directory / "d3d12SDKLayers.dll") !=
            (std::string_view(argv[1]) == "1"))
    {
        std::cerr << "Unexpected Agility SDK deployment in " << std::filesystem::absolute(directory)
                  << '\n';
        return 1;
    }
    return 0;
}
