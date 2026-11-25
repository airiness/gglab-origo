#include "ShaderCompiler.h"

#include "CompilerLibraries.h"
#include "Manifest.h"
#include "PathEncoding.h"

#include <array>
#include <cstddef>
#include <iostream>
#include <iterator>
#include <limits>
#include <span>
#include <stdexcept>
#include <utility>

namespace origo::shaderc
{
    namespace fs = std::filesystem;
    using Slang::ComPtr;

    namespace
    {
        struct Target
        {
            SlangCompileTarget format;
            const char* profile;
            shader::TargetProfile containerProfile;
        };

        constexpr Target kSpirv{SLANG_SPIRV, "spirv_1_6", shader::TargetProfile::VulkanSpirv16};
        constexpr Target kDxil{SLANG_DXIL, "sm_6_6", shader::TargetProfile::D3d12Sm66};

        fs::path FromUtf8(std::string_view utf8)
        {
            return fs::path(std::u8string(utf8.begin(), utf8.end()));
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
                                 "Slang SPIR-V optimizer (slang-glslang.dll)",
                                 "glslang_compile_1_3");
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
                            "Duplicate shader entries for the same stage in variant '" +
                            variant.name + "'");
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
                    CompiledEntry entry{{target.containerProfile, shader::BindingStrategy::Default,
                                         variant.id, stage},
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
                    result =
                        program->getEntryPointCode(static_cast<SlangInt>(index), targetIndex,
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
                        fs::absolute(FromUtf8(loaded->getDependencyFilePath(file)))
                            .lexically_normal());
                }
            }
        }
    }

    shader::ShaderEntry CompiledEntry::View() const
    {
        auto* blob = code.get();
        return {key,
                entryPoint,
                groupSize,
                {static_cast<const std::byte*>(blob->getBufferPointer()), blob->getBufferSize()}};
    }

    CompiledProgram::CompiledProgram(const ComPtr<slang::IGlobalSession>& global) : m_Global(global)
    {
    }

    CompiledProgram CompileProgram(const ShaderProgram& declaration, const CompileOptions& options)
    {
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

        CompiledProgram compiled(global);
        compiled.dependencies.insert(declaration.source);
        for (const auto& header : declaration.sharedHeaders)
        {
            compiled.dependencies.insert(header.path);
        }
        for (const auto& variant : declaration.variants)
        {
            CompileVariant(*global.get(), desc, declaration.source, variant, targets, compiled);
        }

        compiled.slangVersion = slangVersion;
        compiled.dxcVersion = std::move(dxcVersion);
        compiled.compilerOptionFields = {"column-major",
                                         debug ? "no-optimization" : "high-optimization",
                                         symbols ? "standard-debug-info" : "no-debug-info"};
        if (options.spirv)
        {
            compiled.compilerOptionFields.push_back("direct-spirv-preserve-entry-name");
        }
        for (const auto& target : targets)
        {
            compiled.compilerOptionFields.push_back(target.profile);
        }
        return compiled;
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
        CompiledProgram compiled(global);
        CompileVariant(*global.get(), desc, "origo_profile.slang", ShaderVariant{"default", 0, {}},
                       targets, compiled,
                       "[shader(\"compute\")]\n[numthreads(1,1,1)]\nvoid checkProfile() {}");
    }
}
