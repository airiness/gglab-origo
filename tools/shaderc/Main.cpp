#include "ContainerFiles.h"
#include "Manifest.h"
#include "PathEncoding.h"
#include "ProgramArtifacts.h"
#include "ShaderCompiler.h"
#include "ShaderContainerFormat.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace shader = origo::shader;
    using namespace origo::shaderc;

    constexpr std::uint32_t kToolProtocolVersion = 2;

    struct CompileCommand
    {
        std::vector<fs::path> manifests;
        std::string program;
        fs::path outputDirectory;
        fs::path stamp;
        CompileOptions compiler;
    };

    CompileCommand ParseOptions(int argc, wchar_t** argv)
    {
        CompileCommand options;
        for (int i = 1; i < argc; ++i)
        {
            const std::wstring_view name = argv[i];
            if (name == L"--spirv")
            {
                options.compiler.spirv = true;
                continue;
            }
            if (name == L"--dxil")
            {
                options.compiler.dxil = true;
                if (i + 1 < argc && !std::wstring_view(argv[i + 1]).starts_with(L"--"))
                {
                    options.compiler.dxcDirectory = fs::absolute(argv[++i]);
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
                options.compiler.configuration = value;
            }
            else if (name == L"--include-directory")
            {
                options.compiler.includeDirectories.push_back(fs::absolute(value));
            }
            else
            {
                throw std::runtime_error("Unknown option " + ToUtf8(name));
            }
        }
        if (options.manifests.empty() || options.program.empty() ||
            options.outputDirectory.empty() || options.stamp.empty() ||
            (!options.compiler.spirv && !options.compiler.dxil))
        {
            throw std::runtime_error(
                "Usage: origo-shaderc --manifest file.json [--manifest file.json ...] "
                "--program Namespace::Name --output-directory dir --stamp file "
                "--configuration name "
                "[--spirv] [--dxil [dxc-directory]] [--include-directory dir ...]");
        }
        return options;
    }

    void RunCompileCommand(const CompileCommand& options)
    {
        const auto programs = LoadManifests(options.manifests);
        const auto selected =
            std::ranges::find(programs, options.program, &ShaderProgram::qualifiedName);
        if (selected == programs.end())
        {
            throw std::runtime_error("Unknown shader program '" + options.program + "'");
        }
        const auto compiled = CompileProgram(*selected, options.compiler);
        WriteProgramArtifacts(*selected, compiled, options.outputDirectory, options.stamp);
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
            RunCompileCommand(ParseOptions(argc, argv));
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "origo-shaderc: " << error.what() << '\n';
        return 1;
    }
}
