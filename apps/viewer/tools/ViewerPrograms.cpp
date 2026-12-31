#include <origo/core/BinaryFile.h>
#include <origo/core/Fnv1a.h>
#include <origo/shader/ShaderContainer.h>

#include <iostream>

// Print the load manifest for the selected build. This tool is not deployed with Viewer.
int main(int argc, char** argv)
{
    if (argc < 2)
    {
        return 1;
    }
    for (int i = 1; i < argc; ++i)
    {
        const auto filename = std::string(argv[i]) + ".orsc";
        const auto path = std::filesystem::path(filename);
        const auto loaded = origo::core::ReadBinaryFile(path);
        const auto* bytes = std::get_if<std::vector<std::byte>>(&loaded);
        if (!bytes)
        {
            std::cerr << "Cannot read " << path << '\n';
            return 1;
        }
        const auto container = origo::shader::ShaderContainer::Open(*bytes);
        if (const auto* error = std::get_if<origo::shader::ContainerError>(&container))
        {
            std::cerr << path << ": " << origo::shader::DescribeContainerError(*error) << '\n';
            return 1;
        }
        auto checksum = origo::core::kFnv1aOffsetBasis;
        origo::core::AppendFnv1aBytes(checksum, *bytes);
        std::cout << "    inline constexpr Program " << argv[i] << "{\"" << filename << "\", "
                  << checksum << "ull};\n";
    }
    return std::cout.flush() ? 0 : 1;
}
