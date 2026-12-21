#include "ShaderVersions.h"

#include <filesystem>
#include <iostream>
#include <string_view>

namespace
{
    constexpr std::uint32_t kIncompatibleToolProtocolVersion = 7;
    constexpr std::uint32_t kIncompatibleContainerFormatVersion = 9;
    static_assert(kIncompatibleToolProtocolVersion != origo::shader::kToolProtocolVersion);
    static_assert(kIncompatibleContainerFormatVersion != origo::shader::kContainerFormatVersion);
}

int main(int argc, char** argv)
{
    const auto name = std::filesystem::path(argv[0]).stem();
    if (argc == 2 && std::string_view(argv[1]) == "--version")
    {
        const auto protocol = name == "bad-protocol" ? kIncompatibleToolProtocolVersion
                                                     : origo::shader::kToolProtocolVersion;
        const auto container = name == "bad-container" ? kIncompatibleContainerFormatVersion
                                                       : origo::shader::kContainerFormatVersion;
        std::cout << "origo-shaderc protocol=" << protocol << " container=" << container << '\n';
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--check-profile")
    {
        if (std::string_view(argv[2]) == "spirv_1_6")
        {
            return 0;
        }
        std::cerr << "Unsupported profile " << argv[2] << '\n';
    }
    return 1;
}
