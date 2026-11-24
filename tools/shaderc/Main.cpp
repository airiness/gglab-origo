#include <slang-com-ptr.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    using Slang::ComPtr;

    struct Options
    {
        fs::path source;
        fs::path outputDirectory;
        fs::path stamp;
        fs::path dxcDirectory;
        std::wstring_view configuration;
        bool spirv = false;
    };

    struct Target
    {
        SlangCompileTarget format;
        const char* profile;
        const char* extension;
    };

    constexpr Target kSpirv{SLANG_SPIRV, "spirv_1_6", ".spv"};
    constexpr Target kDxil{SLANG_DXIL, "sm_6_6", ".dxil"};

    std::string ToUtf8(const fs::path& path)
    {
        const auto utf8 = path.generic_u8string();
        return {utf8.begin(), utf8.end()};
    }

    fs::path FromUtf8(std::string_view utf8)
    {
        return fs::path(std::u8string(utf8.begin(), utf8.end()));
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
            else
            {
                throw std::runtime_error("Unknown option " + ToUtf8(name));
            }
        }
        if (options.source.empty() || options.outputDirectory.empty() || options.stamp.empty() ||
            (!options.spirv && options.dxcDirectory.empty()))
        {
            throw std::runtime_error(
                "Usage: origo-shaderc --source file.slang --output-directory dir --stamp file "
                "--configuration name [--spirv] [--dxil dxc-directory]");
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

    void Write(const fs::path& destination, std::string_view contents)
    {
        const auto temporary = fs::path(destination).concat(L".tmp");
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        stream.exceptions(std::ios::badbit | std::ios::failbit);
        stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        stream.close();
        fs::rename(temporary, destination);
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
        Write(path, contents);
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
            if (!fs::equivalent(FromUtf8(actual), options.dxcDirectory / "dxcompiler.dll"))
            {
                throw std::runtime_error(std::string("Unexpected DXC compiler: ") + actual);
            }
            std::cout << "DXC compiler: " << actual << '\n';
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
            Check(result, "Cannot compile the shader entry point");
        }

        std::vector<std::string> dependencies;
        // Slang reports file dependencies per module, including each module's includes.
        for (SlangInt i = 0; i < session->getLoadedModuleCount(); ++i)
        {
            auto* loaded = session->getLoadedModule(i);
            for (SlangInt32 file = 0; file < loaded->getDependencyFileCount(); ++file)
            {
                dependencies.push_back(
                    EscapeDepfilePath(FromUtf8(loaded->getDependencyFilePath(file))));
            }
        }
        std::ranges::sort(dependencies);
        dependencies.erase(std::unique(dependencies.begin(), dependencies.end()),
                           dependencies.end());
        std::string depfile = EscapeDepfilePath(options.stamp) + ':';
        for (const auto& path : dependencies)
        {
            depfile += ' ';
            depfile += path;
        }
        depfile += '\n';

        const auto header =
            "#pragma once\n\n#include <array>\n#include <cstdint>\n\nnamespace origo::shader::" +
            name + "\n{\n    inline constexpr char kEntryPoint[] = \"" + entryName +
            "\";\n    inline constexpr std::array<std::uint32_t, 3> kThreadGroupSize{" +
            std::to_string(groupSize[0]) + ", " + std::to_string(groupSize[1]) + ", " +
            std::to_string(groupSize[2]) + "};\n}\n";

        fs::create_directories(options.outputDirectory);
        for (std::size_t i = 0; i < targets.size(); ++i)
        {
            auto* blob = binaries[i].get();
            Write(options.outputDirectory / (name + targets[i].extension),
                  {static_cast<const char*>(blob->getBufferPointer()), blob->getBufferSize()});
        }
        WriteHeader(options.outputDirectory / (name + ".h"), header);
        Write(options.outputDirectory / (name + ".d"), depfile);
    }
}

int wmain(int argc, wchar_t** argv)
{
    try
    {
        Compile(ParseOptions(argc, argv));
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "origo-shaderc: " << error.what() << '\n';
        return 1;
    }
}
