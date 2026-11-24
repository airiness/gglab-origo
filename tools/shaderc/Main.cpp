#include "ContainerFiles.h"
#include "DxcVersion.h"
#include "ShaderContainerWriter.h"

#include <slang-com-ptr.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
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
        fs::path source;
        fs::path outputDirectory;
        fs::path stamp;
        fs::path dxcDirectory;
        std::wstring_view configuration;
        std::optional<std::uint64_t> programId;
        std::optional<std::uint64_t> layoutSignature;
        bool spirv = false;
    };

    struct Target
    {
        SlangCompileTarget format;
        const char* profile;
        shader::TargetProfile containerProfile;
    };

    constexpr Target kSpirv{SLANG_SPIRV, "spirv_1_6", shader::TargetProfile::VulkanSpirv16};
    constexpr Target kDxil{SLANG_DXIL, "sm_6_6", shader::TargetProfile::D3d12Sm66};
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

    std::uint64_t ParseId(const wchar_t* value)
    {
        const auto text = ToUtf8(value);
        std::string_view digits(text);
        const bool hex = digits.starts_with("0x");
        if (hex)
        {
            digits.remove_prefix(2);
        }
        std::uint64_t result = 0;
        const auto* end = digits.data() + digits.size();
        const auto parsed = std::from_chars(digits.data(), end, result, hex ? 16 : 10);
        if (parsed.ec != std::errc{} || parsed.ptr != end)
        {
            throw std::runtime_error("Expected an unsigned 64-bit value: " + text);
        }
        return result;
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
            if (i + 1 == argc || std::wstring_view(argv[i + 1]).starts_with(L"--"))
            {
                throw std::runtime_error("Missing value for " + ToUtf8(argv[i]));
            }
            const wchar_t* value = argv[++i];
            if (name == L"--source")
            {
                options.source = fs::absolute(value);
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
            else if (name == L"--dxil")
            {
                options.dxcDirectory = fs::absolute(value);
            }
            else if (name == L"--program-id")
            {
                options.programId = ParseId(value);
            }
            else if (name == L"--layout-signature")
            {
                options.layoutSignature = ParseId(value);
            }
            else
            {
                throw std::runtime_error("Unknown option " + ToUtf8(name));
            }
        }
        if (options.source.empty() || options.outputDirectory.empty() || options.stamp.empty() ||
            !options.programId || !options.layoutSignature ||
            (!options.spirv && options.dxcDirectory.empty()))
        {
            throw std::runtime_error(
                "Usage: origo-shaderc --source file.slang --output-directory dir --stamp file "
                "--configuration name --program-id id --layout-signature signature "
                "[--spirv] [--dxil dxc-directory]");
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

    bool IsIdentifier(std::string_view value)
    {
        constexpr std::string_view letters =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_";
        constexpr std::string_view characters =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789";
        return !value.empty() && letters.contains(value.front()) &&
               value.find_first_not_of(characters) == std::string_view::npos;
    }

    void Compile(const Options& options)
    {
        const std::string name = ToUtf8(options.source.stem());
        if (!IsIdentifier(name))
        {
            throw std::runtime_error("The source name must be a C++ identifier");
        }

        ComPtr<slang::IGlobalSession> global;
        Check(slang::createGlobalSession(global.writeRef()), "Cannot initialize Slang");
        const std::string_view slangVersion = global->getBuildTagString();
        if (slangVersion != ORIGO_SLANG_VERSION)
        {
            throw std::runtime_error("Unexpected Slang version: " + std::string(slangVersion));
        }
        std::cout << "Slang " << slangVersion << '\n';
        std::vector<Target> targets;
        std::string dxcVersion;
        if (options.spirv)
        {
            targets.push_back(kSpirv);
        }
        if (!options.dxcDirectory.empty())
        {
            targets.push_back(kDxil);
            global->setDownstreamCompilerPath(SLANG_PASS_THROUGH_DXC,
                                              ToUtf8(options.dxcDirectory).c_str());
            ComPtr<slang::IBlob> library;
            Check(global->getDownstreamCompilerPath(SLANG_PASS_THROUGH_DXC, library.writeRef()),
                  "Cannot load the specified DXC compiler");
            const auto actual = static_cast<const char*>(library->getBufferPointer());
            const auto compiler = FromUtf8(actual);
            if (!fs::equivalent(compiler, options.dxcDirectory / "dxcompiler.dll"))
            {
                throw std::runtime_error(std::string("Unexpected DXC compiler: ") + actual);
            }
            dxcVersion = ReadDxcVersion(compiler);
            std::cout << "DXC " << dxcVersion << " compiler: " << actual << '\n';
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
        const slang::CompilerOptionEntry spirvOptions[]{
            {slang::CompilerOptionName::EmitSpirvDirectly,
             {slang::CompilerOptionValueKind::Int, 1}},
            {slang::CompilerOptionName::VulkanUseEntryPointName,
             {slang::CompilerOptionValueKind::Int, 1}},
        };
        std::vector<slang::TargetDesc> targetDescriptions;
        for (const Target& target : targets)
        {
            slang::TargetDesc desc{};
            desc.format = target.format;
            desc.profile = global->findProfile(target.profile);
            if (target.format == SLANG_SPIRV)
            {
                desc.compilerOptionEntries = spirvOptions;
                desc.compilerOptionEntryCount = std::size(spirvOptions);
            }
            targetDescriptions.push_back(desc);
        }

        const std::string searchPath = ToUtf8(options.source.parent_path());
        const char* searchPaths[] = {searchPath.c_str()};
        slang::SessionDesc desc{};
        desc.targets = targetDescriptions.data();
        desc.targetCount = static_cast<SlangInt>(targetDescriptions.size());
        desc.searchPaths = searchPaths;
        desc.searchPathCount = std::size(searchPaths);
        desc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
        desc.compilerOptionEntries = compilerOptions;
        desc.compilerOptionEntryCount = std::size(compilerOptions);
        ComPtr<slang::ISession> session;
        Check(global->createSession(desc, session.writeRef()), "Cannot create a Slang session");

        ComPtr<slang::IBlob> diagnostics;
        auto* module = session->loadModule(ToUtf8(options.source).c_str(), diagnostics.writeRef());
        PrintDiagnostics(diagnostics);
        if (!module || module->getDefinedEntryPointCount() != 1)
        {
            throw std::runtime_error("Expected one declared shader entry point");
        }
        ComPtr<slang::IEntryPoint> entry;
        Check(module->getDefinedEntryPoint(0, entry.writeRef()), "Cannot find shader entry point");
        slang::IComponentType* components[] = {module, entry.get()};
        ComPtr<slang::IComponentType> composite;
        auto result = session->createCompositeComponentType(
            components, std::size(components), composite.writeRef(), diagnostics.writeRef());
        PrintDiagnostics(diagnostics);
        Check(result, "Cannot compose the shader program");
        ComPtr<slang::IComponentType> program;
        result = composite->link(program.writeRef(), diagnostics.writeRef());
        PrintDiagnostics(diagnostics);
        Check(result, "Cannot link the shader program");

        std::vector<ComPtr<slang::IBlob>> binaries;
        std::string entryName;
        std::array<SlangUInt, 3> groupSize{};
        for (SlangInt i = 0; i < desc.targetCount; ++i)
        {
            auto* layout = program->getLayout(i, diagnostics.writeRef());
            PrintDiagnostics(diagnostics);
            auto* reflection = layout ? layout->getEntryPointByIndex(0) : nullptr;
            if (!reflection || reflection->getStage() != SLANG_STAGE_COMPUTE)
            {
                throw std::runtime_error("Expected a compute entry point");
            }
            const char* exportName = reflection->getNameOverride();
            if (!exportName)
            {
                exportName = reflection->getName();
            }
            std::array<SlangUInt, 3> targetGroupSize{};
            reflection->getComputeThreadGroupSize(targetGroupSize.size(), targetGroupSize.data());
            if (!exportName || !IsIdentifier(exportName) ||
                (i != 0 && (entryName != exportName || groupSize != targetGroupSize)))
            {
                throw std::runtime_error("Unexpected compute entry metadata");
            }
            entryName = exportName;
            groupSize = targetGroupSize;
            result = program->getEntryPointCode(0, i, binaries.emplace_back().writeRef(),
                                                diagnostics.writeRef());
            PrintDiagnostics(diagnostics);
            const auto* profile = targets[static_cast<std::size_t>(i)].profile;
            if (SLANG_FAILED(result))
            {
                throw std::runtime_error(std::string("Cannot compile profile ") + profile);
            }
            std::cout << "Compiled " << profile << '\n';
        }

        std::vector<fs::path> dependencies{options.source.lexically_normal()};
        // Slang reports file dependencies per module, including each module's includes.
        for (SlangInt i = 0; i < session->getLoadedModuleCount(); ++i)
        {
            auto* loaded = session->getLoadedModule(i);
            for (SlangInt32 file = 0; file < loaded->getDependencyFileCount(); ++file)
            {
                dependencies.push_back(
                    fs::absolute(FromUtf8(loaded->getDependencyFilePath(file))).lexically_normal());
            }
        }
        std::ranges::sort(dependencies);
        dependencies.erase(std::unique(dependencies.begin(), dependencies.end()),
                           dependencies.end());
        std::string depfile = EscapeDepfilePath(options.stamp) + ':';
        std::uint64_t sourceHash = kHashSeed;
        for (const auto& path : dependencies)
        {
            depfile += ' ';
            depfile += EscapeDepfilePath(path);
            const auto relative = path.lexically_relative(options.source.parent_path());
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
        std::array<std::uint32_t, 3> wireGroupSize{};
        for (std::size_t axis = 0; axis < groupSize.size(); ++axis)
        {
            if (groupSize[axis] > (std::numeric_limits<std::uint32_t>::max)())
            {
                throw std::runtime_error("Thread group size exceeds the container field width");
            }
            wireGroupSize[axis] = static_cast<std::uint32_t>(groupSize[axis]);
        }
        std::vector<shader::ShaderEntry> entries;
        for (std::size_t i = 0; i < targets.size(); ++i)
        {
            const auto& target = targets[i];
            auto* blob = binaries[i].get();
            HashField(optionsHash, target.profile);
            entries.push_back(
                {{target.containerProfile, shader::BindingStrategy::Default, 0,
                  shader::ShaderStage::Compute},
                 entryName,
                 wireGroupSize,
                 {static_cast<const std::byte*>(blob->getBufferPointer()), blob->getBufferSize()}});
        }
        const shader::ShaderIdentity identity{*options.programId, *options.layoutSignature};
        auto encoded = shader::EncodeShaderContainer(
            identity, {slangVersion, dxcVersion, optionsHash, sourceHash}, entries);
        if (const auto* error = std::get_if<shader::ContainerError>(&encoded))
        {
            throw std::runtime_error(std::string(shader::DescribeContainerError(*error)));
        }
        const auto& bytes = std::get<std::vector<std::byte>>(encoded);

        const auto header =
            "#pragma once\n\n#include <array>\n#include <cstdint>\n\nnamespace origo::shader::" +
            name + "\n{\n    inline constexpr char kEntryPoint[] = \"" + entryName +
            "\";\n    inline constexpr std::uint64_t kProgramId = " +
            std::to_string(identity.programId) +
            "ull;\n    inline constexpr std::uint64_t kLayoutSignature = " +
            std::to_string(identity.layoutSignature) +
            "ull;\n    inline constexpr std::array<std::uint32_t, 3> kThreadGroupSize{" +
            std::to_string(groupSize[0]) + ", " + std::to_string(groupSize[1]) + ", " +
            std::to_string(groupSize[2]) + "};\n}\n";

        fs::create_directories(options.outputDirectory);
        WriteHeader(options.outputDirectory / (name + ".h"), header);
        WriteFile(options.outputDirectory / (name + ".d"), depfile);
        WriteFile(options.outputDirectory / (name + ".orsc"),
                  {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
    }
}

int wmain(int argc, wchar_t** argv)
{
    try
    {
        if (argc > 1 && std::wstring_view(argv[1]) == L"--dump")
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
