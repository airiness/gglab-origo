#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace origo::shaderc
{
    struct ShaderVariant
    {
        std::string name;
        std::uint64_t id;
        std::map<std::string, std::string> macros;
    };

    struct SharedHeader
    {
        std::string includeName;
        std::filesystem::path path;
    };

    struct ShaderProgram
    {
        std::string name;
        std::string nameSpace;
        std::string qualifiedName;
        std::filesystem::path source;
        std::uint64_t id;
        std::vector<std::string> entryPoints;
        std::vector<ShaderVariant> variants;
        std::vector<SharedHeader> sharedHeaders;
        std::vector<std::string> bindlessStructuredTypes;
        bool bindless = false;
    };

    class ShaderIdRegistry
    {
    public:
        void Add(std::uint64_t id, std::string_view qualifiedName);

    private:
        std::map<std::uint64_t, std::string> m_Names;
    };

    bool IsIdentifier(std::string_view name);
    std::vector<ShaderProgram> ParseManifest(std::string_view json,
                                             const std::filesystem::path& origin,
                                             ShaderIdRegistry& ids);
    std::vector<ShaderProgram> LoadManifests(std::span<const std::filesystem::path> manifests);
}
