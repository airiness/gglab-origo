#pragma once

#include "SharedLayout.h"

#include <origo/shader/ShaderContainer.h>

#include <slang-com-ptr.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace origo::shaderc
{
    struct ShaderProgram;

    struct CompileOptions
    {
        std::filesystem::path dxcDirectory;
        std::vector<std::filesystem::path> includeDirectories;
        std::wstring_view configuration;
        bool spirv = false;
        bool dxil = false;
    };

    struct CompiledEntry
    {
        shader::ShaderKey key;
        std::string entryPoint;
        std::array<std::uint32_t, 3> groupSize{};
        Slang::ComPtr<slang::IBlob> code;
        std::uint32_t passSizeBytes = 0;
        std::uint32_t pushSizeBytes = 0;
        std::uint32_t maxOutputVertices = 0;
        std::uint32_t maxOutputPrimitives = 0;

        // The view borrows the name and bytecode from this entry.
        [[nodiscard]] shader::ShaderEntry View(bool meshProgram) const;
    };

    class CompiledProgram
    {
        // Keep the session and its compiler libraries alive until after the blobs are released.
        Slang::ComPtr<slang::IGlobalSession> m_Global;

    public:
        explicit CompiledProgram(const Slang::ComPtr<slang::IGlobalSession>& global);
        CompiledProgram(CompiledProgram&&) = default;

        std::vector<CompiledEntry> entries;
        std::set<std::filesystem::path> dependencies;
        SharedLayout sharedLayout;
        std::string slangVersion;
        std::string dxcVersion;
        // Ordered fields describing the effective options and profiles used for compilation.
        std::vector<std::string_view> compilerOptionFields;
    };

    [[nodiscard]] CompiledProgram CompileProgram(const ShaderProgram& declaration,
                                                 const CompileOptions& options);
    void CheckProfile(std::string_view profile);
}
