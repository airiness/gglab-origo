#include <filesystem>
#include <iostream>
#include <string_view>

int main(int argc, char** argv)
{
    const auto name = std::filesystem::path(argv[0]).stem();
    if (argc == 2 && std::string_view(argv[1]) == "--version")
    {
        const int protocol = name == "bad-protocol" ? 7 : 1;
        const int container = name == "bad-container" ? 9 : 1;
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
