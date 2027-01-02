#include "ProgramArtifacts.h"

#include "ContainerFiles.h"
#include "Manifest.h"
#include "PathEncoding.h"
#include "ShaderCompiler.h"
#include <origo/core/BinaryFile.h>
#include <origo/core/Fnv1a.h>
#include <origo/shader/ShaderContainerWriter.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace origo::shaderc
{
    namespace fs = std::filesystem;

    namespace
    {
        // Delimit each hashed field by its little-endian byte length.
        void HashField(std::uint64_t& hash, std::span<const std::byte> bytes)
        {
            core::AppendFnv1aLittleEndian64(hash, bytes.size());
            core::AppendFnv1aBytes(hash, bytes);
        }

        void HashField(std::uint64_t& hash, std::string_view text)
        {
            HashField(hash, std::as_bytes(std::span(text)));
        }

        std::uint64_t HashCompilerOptions(std::span<const std::string_view> fields,
                                          const ShaderProgram& declaration)
        {
            std::uint64_t hash = core::kFnv1aOffsetBasis;
            for (const auto field : fields)
            {
                HashField(hash, field);
            }
            if (!declaration.entryPoints.empty())
            {
                HashField(hash, "entry-points");
                HashField(hash, std::to_string(declaration.entryPoints.size()));
                for (const auto& name : declaration.entryPoints)
                {
                    HashField(hash, name);
                }
            }
            for (const auto& variant : declaration.variants)
            {
                HashField(hash, variant.name);
                HashField(hash, std::to_string(variant.macros.size()));
                for (const auto& [name, value] : variant.macros)
                {
                    HashField(hash, name);
                    HashField(hash, value);
                }
            }
            return hash;
        }

        std::string EscapeDepfilePath(const fs::path& path)
        {
            std::string result;
            for (char c : ToUtf8(path))
            {
                if (c == '#' || c == ' ')
                {
                    result += '\\';
                }
                else if (c == '$')
                {
                    result += '$';
                }
                result += c;
            }
            return result;
        }

        std::string GenerateHeader(const ShaderProgram& declaration, const SharedLayout& layout,
                                   shader::ShaderIdentity identity,
                                   std::span<const CompiledEntry> entries)
        {
            std::string header = "#pragma once\n\n#include <cstdint>\n";
            if (layout.UsesUserTypes())
            {
                header += "#include <origo/shader/SharedTypes.h>\n#include <cstddef>\n#include "
                          "<type_traits>\n";
            }
            for (const auto& shared : declaration.sharedHeaders)
            {
                header += "#include \"" + shared.includeName + "\"\n";
            }
            header += "\nnamespace origo::shader::ids::" + declaration.qualifiedName +
                      "\n{\n    inline constexpr std::uint64_t kProgramId = " +
                      std::to_string(identity.programId) +
                      "ull;\n    inline constexpr std::uint64_t kLayoutSignature = " +
                      std::to_string(identity.layoutSignature) + "ull;\n";
            for (const auto& variant : declaration.variants)
            {
                const auto identifier = variant.name == "default" ? "Default" : variant.name;
                header += "    inline constexpr std::uint64_t k" + identifier +
                          "VariantId = " + std::to_string(variant.id) + "ull;\n";
                if (declaration.bindless)
                {
                    constexpr std::pair<shader::ShaderStage, std::string_view> stages[]{
                        {shader::ShaderStage::Vertex, "Vertex"},
                        {shader::ShaderStage::Fragment, "Fragment"},
                        {shader::ShaderStage::Compute, "Compute"},
                        {shader::ShaderStage::Mesh, "Mesh"},
                    };
                    for (const auto& [stage, name] : stages)
                    {
                        const auto entry = std::ranges::find_if(
                            entries,
                            [&](const CompiledEntry& item)
                            {
                                return item.key.variantId == variant.id && item.key.stage == stage;
                            });
                        if (entry != entries.end())
                        {
                            const auto prefix = "    inline constexpr std::uint32_t k" +
                                                identifier + std::string(name);
                            header += prefix +
                                      "PassSizeBytes = " + std::to_string(entry->passSizeBytes) +
                                      "u;\n";
                            header += prefix +
                                      "PushSizeBytes = " + std::to_string(entry->pushSizeBytes) +
                                      "u;\n";
                        }
                    }
                }
            }
            header += "}\n";
            layout.AppendAssertions(header);
            return header;
        }

        void WriteHeader(const fs::path& path, const std::string& contents)
        {
            std::ifstream previous(path, std::ios::binary);
            if (previous)
            {
                const std::string oldContents{std::istreambuf_iterator<char>{previous},
                                              std::istreambuf_iterator<char>{}};
                previous.close();
                if (oldContents == contents)
                {
                    return;
                }
            }
            WriteFile(path, contents);
        }
    }

    void WriteProgramArtifacts(const ShaderProgram& declaration, const CompiledProgram& compiled,
                               const fs::path& outputDirectory, const fs::path& stamp)
    {
        std::string depfile = EscapeDepfilePath(stamp) + ':';
        std::uint64_t sourceHash = core::kFnv1aOffsetBasis;
        for (const auto& path : compiled.dependencies)
        {
            depfile += ' ';
            depfile += EscapeDepfilePath(path);
            const auto relative = path.lexically_relative(declaration.source.parent_path());
            HashField(sourceHash, ToUtf8(relative.empty() ? path : relative));
            const auto loaded = core::ReadBinaryFile(path);
            if (std::holds_alternative<core::BinaryFileError>(loaded))
            {
                throw std::runtime_error("Cannot read file: " + path.string());
            }
            HashField(sourceHash, std::get<std::vector<std::byte>>(loaded));
        }
        depfile += '\n';

        const bool meshProgram =
            std::ranges::any_of(compiled.entries, [](const CompiledEntry& entry)
                                { return entry.key.stage == shader::ShaderStage::Mesh; });
        auto optionsHash = HashCompilerOptions(compiled.compilerOptionFields, declaration);
        if (meshProgram)
        {
            // Preserve the original options hash for all legacy programs. The same source
            // and binding ABI can now also produce a mesh program.
            HashField(optionsHash, "mesh-fragment");
        }
        std::vector<shader::ShaderEntry> entries;
        for (const auto& entry : compiled.entries)
        {
            entries.push_back(entry.View(meshProgram));
        }
        if (compiled.sharedLayout.UsesUserTypes() && declaration.sharedHeaders.empty())
        {
            throw std::runtime_error("A program using OrigoShared types requires sharedHeaders");
        }
        const shader::ShaderIdentity identity{declaration.id, compiled.sharedLayout.GetSignature()};
        auto encoded = shader::EncodeShaderContainer(
            identity, {compiled.slangVersion, compiled.dxcVersion, optionsHash, sourceHash},
            entries);
        if (const auto* error = std::get_if<shader::ContainerError>(&encoded))
        {
            throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
        }
        const auto& bytes = std::get<std::vector<std::byte>>(encoded);
        const auto header =
            GenerateHeader(declaration, compiled.sharedLayout, identity, compiled.entries);

        fs::create_directories(outputDirectory);
        WriteHeader(outputDirectory / (declaration.name + ".h"), header);
        WriteFile(outputDirectory / (declaration.name + ".d"), depfile);
        WriteFile(outputDirectory / (declaration.name + ".orsc"),
                  {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
    }
}
