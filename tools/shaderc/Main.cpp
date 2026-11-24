#include "CompilerLibraries.h"
#include "ContainerFiles.h"
#include "Manifest.h"
#include "ShaderContainerFormat.h"
#include "ShaderContainerWriter.h"
#include "SharedLayout.h"

#include <slang-com-ptr.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace shader = origo::shader;
    using namespace origo::shaderc;
    using Slang::ComPtr;

    struct Options
    {
        std::vector<fs::path> manifests;
        std::string program;
        fs::path outputDirectory;
        fs::path stamp;
        fs::path dxcDirectory;
        std::wstring_view configuration;
        bool spirv = false;
        bool dxil = false;
    };

    struct Target
    {
        SlangCompileTarget format;
        const char* profile;
        shader::TargetProfile containerProfile;
    };

    constexpr Target kSpirv{SLANG_SPIRV, "spirv_1_6", shader::TargetProfile::VulkanSpirv16};
    constexpr Target kDxil{SLANG_DXIL, "sm_6_6", shader::TargetProfile::D3d12Sm66};
    constexpr std::uint32_t kToolProtocolVersion = 1;
    constexpr std::uint64_t kHashSeed = 14695981039346656037ull;

    std::string ToUtf8(const fs::path& path)
    {
        const auto utf8 = path.generic_u8string();
        return {utf8.begin(), utf8.end()};
    }

    fs::path FromUtf8(std::string_view utf8)
    {
        return fs::path(std::u8string(utf8.begin(), utf8.end()));
    }

    // Delimit each hashed field by its little-endian byte length.
    void HashField(std::uint64_t& hash, std::span<const std::byte> bytes)
    {
        constexpr std::uint64_t prime = 1099511628211ull;
        const auto length = static_cast<std::uint64_t>(bytes.size());
        for (unsigned i = 0; i < 64; i += 8)
        {
            hash = (hash ^ ((length >> i) & 0xff)) * prime;
        }
        for (const auto value : bytes)
        {
            hash = (hash ^ std::to_integer<unsigned char>(value)) * prime;
        }
    }

    void HashField(std::uint64_t& hash, std::string_view text)
    {
        HashField(hash, std::as_bytes(std::span(text)));
    }

    Options ParseOptions(int argc, wchar_t** argv)
    {
        Options options;
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring_view name = argv[i];
            if (name == L"--spirv")
            {
                options.spirv = true;
                continue;
            }
            if (name == L"--dxil")
            {
                options.dxil = true;
                if (i + 1 < argc && !std::wstring_view(argv[i + 1]).starts_with(L"--"))
                {
                    options.dxcDirectory = fs::absolute(argv[++i]);
                }
                continue;
            }
            if (i + 1 == argc || std::wstring_view(argv[i + 1]).starts_with(L"--"))
            {
                throw std::runtime_error("Missing value for " + ToUtf8(argv[i]));
            }
            const wchar_t* value = argv[++i];
            if (name == L"--manifest")
            {
                options.manifests.push_back(fs::absolute(value));
            }
            else if (name == L"--program")
            {
                options.program = ToUtf8(value);
            }
            else if (name == L"--output-directory")
            {
                options.outputDirectory = fs::absolute(value);
            }
            else if (name == L"--stamp")
            {
                options.stamp = fs::absolute(value);
            }
            else if (name == L"--configuration")
            {
                options.configuration = value;
            }
            else
            {
                throw std::runtime_error("Unknown option " + ToUtf8(name));
            }
        }
        if (options.manifests.empty() || options.program.empty() ||
            options.outputDirectory.empty() || options.stamp.empty() ||
            (!options.spirv && !options.dxil))
        {
            throw std::runtime_error(
                "Usage: origo-shaderc --manifest file.json [--manifest file.json ...] "
                "--program Namespace::Name --output-directory dir --stamp file "
                "--configuration name "
                "[--spirv] [--dxil [dxc-directory]]");
        }
        return options;
    }

    void PrintDiagnostics(ComPtr<slang::IBlob>& diagnostics)
    {
        if (diagnostics)
        {
            std::cerr << static_cast<const char*>(diagnostics->getBufferPointer());
            diagnostics.setNull();
        }
    }

    void Check(SlangResult result, const char* operation)
    {
        if (SLANG_FAILED(result))
        {
            throw std::runtime_error(operation);
        }
    }

    ComPtr<slang::IGlobalSession> OpenSlang()
    {
        ComPtr<slang::IGlobalSession> global;
        Check(slang::createGlobalSession(global.writeRef()), "Cannot initialize Slang");
        const std::string_view version = global->getBuildTagString();
        if (version != ORIGO_SLANG_VERSION)
        {
            throw std::runtime_error("Unexpected Slang version: " + std::string(version));
        }
        std::cout << "Slang " << version << '\n';
        return global;
    }

    std::string ConfigureDxc(slang::IGlobalSession& global, const fs::path& directory)
    {
        CheckDxcComponents(directory);
        global.setDownstreamCompilerPath(SLANG_PASS_THROUGH_DXC, ToUtf8(directory).c_str());
        ComPtr<slang::IBlob> library;
        Check(global.getDownstreamCompilerPath(SLANG_PASS_THROUGH_DXC, library.writeRef()),
              "Cannot load the specified DXC compiler");
        const auto actual = static_cast<const char*>(library->getBufferPointer());
        const auto compiler = FromUtf8(actual);
        if (!fs::equivalent(compiler, directory / "dxcompiler.dll"))
        {
            throw std::runtime_error(std::string("Unexpected DXC compiler: ") + actual);
        }
        const auto version = ReadDxcVersion(compiler);
        std::cout << "DXC " << version << " compiler: " << actual << '\n';
        return version;
    }

    void CheckSpirvOptimizer()
    {
        // Slang can return bytecode after an optimizer load failure.
        CheckCompilerLibrary(GetHostToolDirectory() / "slang-glslang.dll",
                             "Slang SPIR-V optimizer (slang-glslang.dll)", "glslang_compile_1_3");
    }

    slang::TargetDesc DescribeTarget(slang::IGlobalSession& global, const Target& target)
    {
        static constexpr slang::CompilerOptionEntry spirvOptions[]{
            {slang::CompilerOptionName::EmitSpirvDirectly,
             {slang::CompilerOptionValueKind::Int, 1}},
            {slang::CompilerOptionName::VulkanUseEntryPointName,
             {slang::CompilerOptionValueKind::Int, 1}},
        };
        slang::TargetDesc desc{};
        desc.format = target.format;
        desc.profile = global.findProfile(target.profile);
        if (desc.profile == SLANG_PROFILE_UNKNOWN)
        {
            throw std::runtime_error(std::string("Unsupported profile ") + target.profile);
        }
        if (target.format == SLANG_SPIRV)
        {
            desc.compilerOptionEntries = spirvOptions;
            desc.compilerOptionEntryCount = std::size(spirvOptions);
        }
        return desc;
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

    shader::ShaderStage GetStage(SlangStage stage)
    {
        switch (stage)
        {
        case SLANG_STAGE_VERTEX:
            return shader::ShaderStage::Vertex;
        case SLANG_STAGE_FRAGMENT:
            return shader::ShaderStage::Fragment;
        case SLANG_STAGE_COMPUTE:
            return shader::ShaderStage::Compute;
        default:
            throw std::runtime_error("Unsupported shader stage " + std::to_string(stage));
        }
    }

    struct CompiledEntry
    {
        shader::ShaderKey key;
        std::string entryPoint;
        std::array<std::uint32_t, 3> groupSize{};
        ComPtr<slang::IBlob> code;
    };

    struct CompiledProgram
    {
        std::vector<CompiledEntry> entries;
        std::set<fs::path> dependencies;
        SharedLayout sharedLayout;
    };

    void CompileVariant(slang::IGlobalSession& global, slang::SessionDesc desc,
                        const fs::path& sourcePath, const ShaderVariant& variant,
                        std::span<const Target> targets, CompiledProgram& compiled,
                        const char* inMemorySource = nullptr)
    {
        std::vector<slang::PreprocessorMacroDesc> macros;
        for (const auto& [name, value] : variant.macros)
        {
            macros.push_back({name.c_str(), value.c_str()});
        }
        desc.preprocessorMacros = macros.data();
        desc.preprocessorMacroCount = static_cast<SlangInt>(macros.size());
        ComPtr<slang::ISession> session;
        Check(global.createSession(desc, session.writeRef()), "Cannot create a Slang session");

        ComPtr<slang::IBlob> diagnostics;
        const auto source = ToUtf8(sourcePath);
        auto* module =
            inMemorySource
                ? session->loadModuleFromSourceString("origo_profile", source.c_str(),
                                                      inMemorySource, diagnostics.writeRef())
                : session->loadModule(source.c_str(), diagnostics.writeRef());
        PrintDiagnostics(diagnostics);
        if (!module || module->getDefinedEntryPointCount() == 0)
        {
            throw std::runtime_error("No declared shader entry points");
        }
        std::vector<ComPtr<slang::IEntryPoint>> entryPoints;
        std::vector<slang::IComponentType*> components{module};
        for (SlangInt32 i = 0; i < module->getDefinedEntryPointCount(); ++i)
        {
            auto& entry = entryPoints.emplace_back();
            Check(module->getDefinedEntryPoint(i, entry.writeRef()),
                  "Cannot discover shader entry point");
            components.push_back(entry.get());
        }
        ComPtr<slang::IComponentType> composite;
        auto result = session->createCompositeComponentType(
            components.data(), static_cast<SlangInt>(components.size()), composite.writeRef(),
            diagnostics.writeRef());
        PrintDiagnostics(diagnostics);
        Check(result, "Cannot compose the shader program");
        ComPtr<slang::IComponentType> program;
        result = composite->link(program.writeRef(), diagnostics.writeRef());
        PrintDiagnostics(diagnostics);
        Check(result, "Cannot link the shader program");

        for (SlangInt targetIndex = 0; targetIndex < desc.targetCount; ++targetIndex)
        {
            const auto& target = targets[static_cast<std::size_t>(targetIndex)];
            auto* layout = program->getLayout(targetIndex, diagnostics.writeRef());
            PrintDiagnostics(diagnostics);
            if (!layout || layout->getEntryPointCount() != entryPoints.size())
            {
                throw std::runtime_error("Cannot reflect the declared shader entry points");
            }
            // Read the linked declaration layout before target code generation strips unused data.
            compiled.sharedLayout.Add(*layout, variant.name, target.profile);
            std::set<shader::ShaderStage> stages;
            for (std::size_t index = 0; index < entryPoints.size(); ++index)
            {
                auto* reflection = layout->getEntryPointByIndex(index);
                const auto stage = GetStage(reflection->getStage());
                if (!stages.insert(stage).second)
                {
                    throw std::runtime_error(
                        "Duplicate shader entries for the same stage in variant '" + variant.name +
                        "'");
                }
                const char* name = reflection->getNameOverride();
                if (!name)
                {
                    name = reflection->getName();
                }
                if (!name || !IsIdentifier(name))
                {
                    throw std::runtime_error("Invalid exported shader entry point");
                }
                CompiledEntry entry{
                    {target.containerProfile, shader::BindingStrategy::Default, variant.id, stage},
                    name};
                if (stage == shader::ShaderStage::Compute)
                {
                    std::array<SlangUInt, 3> sizes{};
                    reflection->getComputeThreadGroupSize(sizes.size(), sizes.data());
                    for (std::size_t axis = 0; axis < sizes.size(); ++axis)
                    {
                        if (sizes[axis] > (std::numeric_limits<std::uint32_t>::max)())
                        {
                            throw std::runtime_error(
                                "Thread group size exceeds container field width");
                        }
                        entry.groupSize[axis] = static_cast<std::uint32_t>(sizes[axis]);
                    }
                }
                result = program->getEntryPointCode(static_cast<SlangInt>(index), targetIndex,
                                                    entry.code.writeRef(), diagnostics.writeRef());
                PrintDiagnostics(diagnostics);
                if (SLANG_FAILED(result))
                {
                    throw std::runtime_error(std::string("Cannot compile profile ") +
                                             target.profile + ", variant " + variant.name +
                                             ", entry " + name);
                }
                compiled.entries.push_back(std::move(entry));
            }
            std::cout << "Compiled " << target.profile << " (" << variant.name << ")\n";
        }

        // Each variant has a fresh Slang session and can load a different set of includes.
        for (SlangInt i = 0; i < session->getLoadedModuleCount(); ++i)
        {
            auto* loaded = session->getLoadedModule(i);
            for (SlangInt32 file = 0; file < loaded->getDependencyFileCount(); ++file)
            {
                compiled.dependencies.insert(
                    fs::absolute(FromUtf8(loaded->getDependencyFilePath(file))).lexically_normal());
            }
        }
    }

    void CheckProfile(std::string_view profile)
    {
        const Target targets[]{profile == kSpirv.profile ? kSpirv : kDxil};
        const auto& target = targets[0];
        if (profile != target.profile)
        {
            throw std::runtime_error("Unsupported profile " + std::string(profile));
        }
        auto global = OpenSlang();
        if (target.format == SLANG_SPIRV)
        {
            CheckSpirvOptimizer();
        }
        else
        {
            ConfigureDxc(*global.get(), GetHostToolDirectory());
        }
        const auto targetDesc = DescribeTarget(*global.get(), target);
        const slang::CompilerOptionEntry optimization{
            slang::CompilerOptionName::Optimization,
            {slang::CompilerOptionValueKind::Int, SLANG_OPTIMIZATION_LEVEL_HIGH}};
        slang::SessionDesc desc{};
        desc.targets = &targetDesc;
        desc.targetCount = 1;
        desc.compilerOptionEntries = &optimization;
        desc.compilerOptionEntryCount = 1;
        CompiledProgram compiled;
        CompileVariant(*global.get(), desc, "origo_profile.slang", ShaderVariant{"default", 0, {}},
                       targets, compiled,
                       "[shader(\"compute\")]\n[numthreads(1,1,1)]\nvoid checkProfile() {}");
    }

    void Compile(const Options& options)
    {
        const auto programs = LoadManifests(options.manifests);
        const auto selected =
            std::ranges::find(programs, options.program, &ShaderProgram::qualifiedName);
        if (selected == programs.end())
        {
            throw std::runtime_error("Unknown shader program '" + options.program + "'");
        }
        const ShaderProgram& declaration = *selected;

        auto global = OpenSlang();
        const std::string_view slangVersion = global->getBuildTagString();
        std::vector<Target> targets;
        std::string dxcVersion;
        if (options.spirv)
        {
            CheckSpirvOptimizer();
            targets.push_back(kSpirv);
        }
        if (options.dxil)
        {
            targets.push_back(kDxil);
            dxcVersion =
                ConfigureDxc(*global.get(), options.dxcDirectory.empty() ? GetHostToolDirectory()
                                                                         : options.dxcDirectory);
        }

        const bool debug = options.configuration == L"Debug";
        const bool symbols = debug || options.configuration == L"Develop";
        const slang::CompilerOptionEntry compilerOptions[]{
            {slang::CompilerOptionName::Optimization,
             {slang::CompilerOptionValueKind::Int,
              static_cast<std::int32_t>(debug ? SLANG_OPTIMIZATION_LEVEL_NONE
                                              : SLANG_OPTIMIZATION_LEVEL_HIGH)}},
            {slang::CompilerOptionName::DebugInformation,
             {slang::CompilerOptionValueKind::Int,
              static_cast<std::int32_t>(symbols ? SLANG_DEBUG_INFO_LEVEL_STANDARD
                                                : SLANG_DEBUG_INFO_LEVEL_NONE)}},
        };
        std::vector<slang::TargetDesc> targetDescriptions;
        for (const Target& target : targets)
        {
            targetDescriptions.push_back(DescribeTarget(*global.get(), target));
        }

        const std::string searchPath = ToUtf8(declaration.source.parent_path());
        const char* searchPaths[] = {searchPath.c_str()};
        slang::SessionDesc desc{};
        desc.targets = targetDescriptions.data();
        desc.targetCount = static_cast<SlangInt>(targetDescriptions.size());
        desc.searchPaths = searchPaths;
        desc.searchPathCount = std::size(searchPaths);
        desc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
        desc.compilerOptionEntries = compilerOptions;
        desc.compilerOptionEntryCount = std::size(compilerOptions);

        CompiledProgram compiled;
        compiled.dependencies.insert(declaration.source);
        for (const auto& header : declaration.sharedHeaders)
        {
            compiled.dependencies.insert(header.path);
        }
        for (const auto& variant : declaration.variants)
        {
            CompileVariant(*global.get(), desc, declaration.source, variant, targets, compiled);
        }

        std::string depfile = EscapeDepfilePath(options.stamp) + ':';
        std::uint64_t sourceHash = kHashSeed;
        for (const auto& path : compiled.dependencies)
        {
            depfile += ' ';
            depfile += EscapeDepfilePath(path);
            const auto relative = path.lexically_relative(declaration.source.parent_path());
            HashField(sourceHash, ToUtf8(relative.empty() ? path : relative));
            HashField(sourceHash, ReadFile(path));
        }
        depfile += '\n';

        std::uint64_t optionsHash = kHashSeed;
        HashField(optionsHash, "column-major");
        HashField(optionsHash, debug ? "no-optimization" : "high-optimization");
        HashField(optionsHash, symbols ? "standard-debug-info" : "no-debug-info");
        if (options.spirv)
        {
            HashField(optionsHash, "direct-spirv-preserve-entry-name");
        }

        for (const auto& target : targets)
        {
            HashField(optionsHash, target.profile);
        }
        for (const auto& variant : declaration.variants)
        {
            HashField(optionsHash, variant.name);
            HashField(optionsHash, std::to_string(variant.macros.size()));
            for (const auto& [name, value] : variant.macros)
            {
                HashField(optionsHash, name);
                HashField(optionsHash, value);
            }
        }
        std::vector<shader::ShaderEntry> entries;
        for (const auto& entry : compiled.entries)
        {
            auto* blob = entry.code.get();
            entries.push_back(
                {entry.key,
                 entry.entryPoint,
                 entry.groupSize,
                 {static_cast<const std::byte*>(blob->getBufferPointer()), blob->getBufferSize()}});
        }
        if (!compiled.sharedLayout.Empty() && declaration.sharedHeaders.empty())
        {
            throw std::runtime_error("A program using OrigoShared types requires sharedHeaders");
        }
        const shader::ShaderIdentity identity{declaration.id, compiled.sharedLayout.GetSignature()};
        auto encoded = shader::EncodeShaderContainer(
            identity, {slangVersion, dxcVersion, optionsHash, sourceHash}, entries);
        if (const auto* error = std::get_if<shader::ContainerError>(&encoded))
        {
            throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
        }
        const auto& bytes = std::get<std::vector<std::byte>>(encoded);

        std::string header = "#pragma once\n\n#include <cstdint>\n";
        if (!compiled.sharedLayout.Empty())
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
        }
        header += "}\n";
        compiled.sharedLayout.AppendAssertions(header);

        fs::create_directories(options.outputDirectory);
        WriteHeader(options.outputDirectory / (declaration.name + ".h"), header);
        WriteFile(options.outputDirectory / (declaration.name + ".d"), depfile);
        WriteFile(options.outputDirectory / (declaration.name + ".orsc"),
                  {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
    }
}

int wmain(int argc, wchar_t** argv)
{
    try
    {
        const std::wstring_view command = argc > 1 ? argv[1] : L"";
        if (command == L"--version")
        {
            if (argc != 2)
            {
                throw std::runtime_error("Usage: origo-shaderc --version");
            }
            std::cout << "origo-shaderc protocol=" << kToolProtocolVersion
                      << " container=" << shader::wire::kVersion << '\n';
        }
        else if (command == L"--check-profile")
        {
            if (argc != 3)
            {
                throw std::runtime_error("Usage: origo-shaderc --check-profile <profile>");
            }
            CheckProfile(ToUtf8(argv[2]));
        }
        else if (command == L"--dump")
        {
            if (argc != 3 && !(argc == 5 && std::wstring_view(argv[3]) == L"--extract"))
            {
                throw std::runtime_error("Usage: origo-shaderc --dump file.orsc [--extract dir]");
            }
            DumpContainer(argv[2], argc == 5 ? fs::path(argv[4]) : fs::path{});
        }
        else
        {
            Compile(ParseOptions(argc, argv));
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "origo-shaderc: " << error.what() << '\n';
        return 1;
    }
}
