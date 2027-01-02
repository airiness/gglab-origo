#include "ShaderCompiler.h"

#include <origo/shader/BindlessAbi.h>
#include "BindlessLayout.h"
#include "BindlessResources.h"
#include "CompilerLibraries.h"
#include "Manifest.h"
#include "PathEncoding.h"
#include "SpirvDebugInfo.h"

#include <origo/core/Require.h>
#include <origo/platform/ExecutableDirectory.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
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
        namespace abi = shader::bindless;
        constexpr const char* kExecutableUnavailable = "Cannot locate the shaderc executable";

        struct Target
        {
            SlangCompileTarget format;
            const char* profile;
            shader::TargetProfile containerProfile;
            shader::BindingStrategy bindlessStrategy;
            std::string_view bindingOptions;
            bool emit = true;
        };

        const std::string kSpirvBindingOptions = std::format(
            "vulkan-mutable-v1:set{}-s{}-r{}/set{}-ubo{}/push{}:vfc", abi::kVulkanGlobalSet,
            abi::kVulkanSamplerBinding, abi::kVulkanResourceBinding, abi::kVulkanPassSet,
            abi::kVulkanPassBinding, abi::kPushDataSizeBytes);
        const Target kSpirv{SLANG_SPIRV, "spirv_1_6", shader::TargetProfile::VulkanSpirv16,
                            shader::BindingStrategy::VulkanMutableV1, kSpirvBindingOptions};
        const std::string kDxilBindingOptions = std::format(
            "d3d12-direct-v1:b{}-b{}-space{}/root-constants{}:vfc", abi::kD3d12PassRegister,
            abi::kD3d12PushRegister, abi::kD3d12ConstantRegisterSpace, abi::kPushWordCount);
        const Target kDxil{SLANG_DXIL, "sm_6_6", shader::TargetProfile::D3d12Sm66,
                           shader::BindingStrategy::D3d12DirectV1, kDxilBindingOptions};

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

        std::string ConfigureDxc(slang::IGlobalSession& global, fs::path directory)
        {
            if (directory.empty())
            {
                auto executableDirectory = platform::GetExecutableDirectory();
                auto* path = std::get_if<fs::path>(&executableDirectory);
                core::Require(path != nullptr, kExecutableUnavailable);
                directory = std::move(*path);
            }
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
            const auto directory = platform::GetExecutableDirectory();
            const auto* path = std::get_if<fs::path>(&directory);
            core::Require(path != nullptr, kExecutableUnavailable);
            CheckCompilerLibrary(*path / "slang-glslang.dll",
                                 "Slang SPIR-V optimizer (slang-glslang.dll)",
                                 "glslang_compile_1_3");
        }

        slang::TargetDesc DescribeTarget(slang::IGlobalSession& global, const Target& target,
                                         bool bindless = false)
        {
            static constexpr slang::CompilerOptionEntry emitSpirv{
                slang::CompilerOptionName::EmitSpirvDirectly,
                {slang::CompilerOptionValueKind::Int, 1}};
            static constexpr slang::CompilerOptionEntry useEntryPointName{
                slang::CompilerOptionName::VulkanUseEntryPointName,
                {slang::CompilerOptionValueKind::Int, 1}};
            static constexpr slang::CompilerOptionEntry bindlessSpace{
                slang::CompilerOptionName::BindlessSpaceIndex,
                {slang::CompilerOptionValueKind::Int, abi::kVulkanGlobalSet}};
            static constexpr slang::CompilerOptionEntry inspectResources{
                slang::CompilerOptionName::DumpIRBefore,
                {.kind = slang::CompilerOptionValueKind::String,
                 .stringValue0 = kBindlessResourcePass}};
            static constexpr std::array spirvOptions{emitSpirv, useEntryPointName};
            static constexpr std::array spirvBindlessOptions{emitSpirv, useEntryPointName,
                                                             bindlessSpace, inspectResources};
            static constexpr std::array dxilBindlessOptions{inspectResources};
            std::span<const slang::CompilerOptionEntry> options;
            slang::TargetDesc desc{};
            desc.format = target.format;
            desc.profile = global.findProfile(target.profile);
            if (desc.profile == SLANG_PROFILE_UNKNOWN)
            {
                throw std::runtime_error(std::string("Unsupported profile ") + target.profile);
            }
            if (target.format == SLANG_SPIRV)
            {
                options = bindless
                              ? std::span<const slang::CompilerOptionEntry>(spirvBindlessOptions)
                              : std::span<const slang::CompilerOptionEntry>(spirvOptions);
            }
            else if (bindless)
            {
                options = dxilBindlessOptions;
            }
            desc.compilerOptionEntries = options.data();
            desc.compilerOptionEntryCount = static_cast<std::uint32_t>(options.size());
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
            case SLANG_STAGE_MESH:
                return shader::ShaderStage::Mesh;
            default:
                throw std::runtime_error("Unsupported shader stage " + std::to_string(stage));
            }
        }

        void ReflectMeshOutputs(slang::EntryPointReflection& reflection, CompiledEntry& entry)
        {
            for (unsigned i = 0; i < reflection.getParameterCount(); ++i)
            {
                auto* type = reflection.getParameterByIndex(i)->getType();
                if (type->getKind() != slang::TypeReflection::Kind::MeshOutput)
                {
                    continue;
                }
                // Slang models mesh output arrays as built-in generic types. The concrete
                // integer argument is the declared bound, independent of SetMeshOutputCounts.
                const std::string_view name = type->getName() ? type->getName() : "";
                if (name != "OutputVertices" && name != "OutputIndices")
                {
                    continue;
                }
                auto* generic = type->getGenericContainer();
                auto* parameter = generic && generic->getValueParameterCount() == 1
                                      ? generic->getValueParameter(0)
                                      : nullptr;
                const auto count = parameter ? generic->getConcreteIntVal(parameter) : 0;
                auto& bound =
                    name == "OutputVertices" ? entry.maxOutputVertices : entry.maxOutputPrimitives;
                if (bound || count <= 0 || !std::in_range<std::uint32_t>(count))
                {
                    throw std::runtime_error("Invalid mesh output bound in " + entry.entryPoint);
                }
                bound = static_cast<std::uint32_t>(count);
            }
            if (!entry.maxOutputVertices || !entry.maxOutputPrimitives)
            {
                throw std::runtime_error("Missing mesh output bounds in " + entry.entryPoint);
            }
        }

        std::vector<ComPtr<slang::IEntryPoint>>
        DiscoverEntryPoints(slang::IModule& module, const ShaderProgram* declaration,
                            const ShaderVariant& variant)
        {
            const auto requested = declaration
                                       ? std::span<const std::string>(declaration->entryPoints)
                                       : std::span<const std::string>{};
            std::set<std::string_view> found;
            std::vector<ComPtr<slang::IEntryPoint>> entries;
            for (SlangInt32 index = 0; index < module.getDefinedEntryPointCount(); ++index)
            {
                ComPtr<slang::IEntryPoint> entry;
                Check(module.getDefinedEntryPoint(index, entry.writeRef()),
                      "Cannot discover shader entry point");
                if (!requested.empty())
                {
                    auto* function = entry->getFunctionReflection();
                    const auto* name = function ? function->getName() : nullptr;
                    if (!name || !std::binary_search(requested.begin(), requested.end(),
                                                     std::string_view(name)))
                    {
                        continue;
                    }
                    if (!found.insert(name).second)
                    {
                        throw std::runtime_error("Ambiguous shader entry point '" +
                                                 std::string(name) + "' in program '" +
                                                 declaration->qualifiedName + "' variant '" +
                                                 variant.name + "'");
                    }
                }
                entries.push_back(std::move(entry));
            }
            for (const auto& name : requested)
            {
                if (!found.contains(name))
                {
                    throw std::runtime_error("Missing shader entry point '" + name +
                                             "' in program '" + declaration->qualifiedName +
                                             "' variant '" + variant.name + "'");
                }
            }
            if (entries.empty())
            {
                throw std::runtime_error("No declared shader entry points");
            }
            return entries;
        }

        void CompileVariant(slang::IGlobalSession& global, slang::SessionDesc desc,
                            const fs::path& sourcePath, const ShaderVariant& variant,
                            std::span<const Target> targets, CompiledProgram& compiled,
                            const ShaderProgram* declaration, const char* inMemorySource = nullptr)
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
            if (!module)
            {
                throw std::runtime_error("No declared shader entry points");
            }
            const auto entryPoints = DiscoverEntryPoints(*module, declaration, variant);
            std::vector<slang::IComponentType*> components{module};
            for (const auto& entry : entryPoints)
            {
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

            const auto* bindless = declaration && declaration->bindless ? declaration : nullptr;
            std::vector<BindlessBlocks> firstLayout;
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
                std::vector<BindlessBlocks> blocks;
                if (bindless)
                {
                    blocks = ValidateBindlessLayout(*layout, target.containerProfile);
                    if (targetIndex == 0)
                    {
                        firstLayout = blocks;
                    }
                    else if (firstLayout != blocks)
                    {
                        throw std::runtime_error(
                            "Bindless pass/push slots disagree across targets in variant '" +
                            variant.name + "'");
                    }
                    compiled.sharedLayout.Add(*layout, variant.name, target.profile,
                                              bindless->bindlessStructuredTypes);
                }
                else
                {
                    compiled.sharedLayout.Add(*layout, variant.name, target.profile);
                }
                if (!target.emit)
                {
                    continue;
                }
                const auto records =
                    bindless ? GetBindlessRecordTypes(*layout, bindless->bindlessStructuredTypes)
                             : BindlessRecordTypes{};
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
                    if (bindless)
                    {
                        entry.passSizeBytes =
                            blocks[index].pass ? blocks[index].pass->sizeBytes : 0;
                        entry.pushSizeBytes =
                            blocks[index].push ? blocks[index].push->sizeBytes : 0;
                    }
                    if (stage == shader::ShaderStage::Mesh)
                    {
                        ReflectMeshOutputs(*reflection, entry);
                    }
                    if (stage == shader::ShaderStage::Compute || stage == shader::ShaderStage::Mesh)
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
                    BindlessCodegenDiagnostics inspection;
                    if (bindless && diagnostics)
                    {
                        inspection = SplitBindlessDiagnostics(
                            static_cast<const char*>(diagnostics->getBufferPointer()));
                        std::cerr << inspection.before << inspection.after;
                    }
                    else
                    {
                        PrintDiagnostics(diagnostics);
                    }
                    if (SLANG_FAILED(result))
                    {
                        throw std::runtime_error(std::string("Cannot compile profile ") +
                                                 target.profile + ", variant " + variant.name +
                                                 ", entry " + name);
                    }
                    if (bindless)
                    {
                        try
                        {
                            ComPtr<slang::IMetadata> metadata;
                            Check(program->getEntryPointMetadata(static_cast<SlangInt>(index),
                                                                 targetIndex, metadata.writeRef()),
                                  "Cannot retrieve Slang entry-point resource metadata");
                            auto* resourceMetadata =
                                metadata ? static_cast<slang::IBindlessResourceMetadata*>(
                                               metadata->castAs(
                                                   slang::IBindlessResourceMetadata::getTypeGuid()))
                                         : nullptr;
                            // The pinned pipeline can skip the inspection pass for an entry
                            // without heap resources. Its post-emit metadata confirms that case.
                            const bool inspected =
                                !inspection.ir.empty() &&
                                ValidateBindlessResources(inspection.ir, entry.key, records);
                            if (inspection.ir.empty() && !resourceMetadata)
                            {
                                throw std::runtime_error(
                                    "Slang did not report bindless resource usage");
                            }
                            if (resourceMetadata && resourceMetadata->usesBindlessResourceHeap() &&
                                !inspected)
                            {
                                throw std::runtime_error(
                                    "Slang emitted an unrecognized bindless heap access");
                            }
                        }
                        catch (const std::runtime_error& error)
                        {
                            throw std::runtime_error(std::string(error.what()) + " [" +
                                                     target.profile + ", variant " + variant.name +
                                                     ", entry " + name + "]");
                        }
                        diagnostics.setNull();
                        entry.key.binding = target.bindlessStrategy;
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

    shader::ShaderEntry CompiledEntry::View(bool meshProgram) const
    {
        auto* blob = code.get();
        return {key,
                entryPoint,
                groupSize,
                {static_cast<const std::byte*>(blob->getBufferPointer()), blob->getBufferSize()},
                maxOutputVertices,
                maxOutputPrimitives,
                meshProgram ? passSizeBytes : 0,
                meshProgram ? pushSizeBytes : 0};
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
        }
        if (options.dxil)
        {
            dxcVersion = ConfigureDxc(*global.get(), options.dxcDirectory);
        }
        // A single-backend build still compares declaration layouts. Only emitted targets
        // run their native code generator and use their downstream compiler libraries.
        if (options.spirv || declaration.bindless)
        {
            targets.push_back(kSpirv);
            targets.back().emit = options.spirv;
        }
        if (options.dxil || declaration.bindless)
        {
            targets.push_back(kDxil);
            targets.back().emit = options.dxil;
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
            targetDescriptions.push_back(
                DescribeTarget(*global.get(), target, declaration.bindless));
        }

        std::vector<std::string> includeNames{ToUtf8(declaration.source.parent_path())};
        for (const auto& directory : options.includeDirectories)
        {
            includeNames.push_back(ToUtf8(directory));
        }
        std::vector<const char*> searchPaths;
        for (const auto& path : includeNames)
        {
            searchPaths.push_back(path.c_str());
        }
        slang::SessionDesc desc{};
        desc.targets = targetDescriptions.data();
        desc.targetCount = static_cast<SlangInt>(targetDescriptions.size());
        desc.searchPaths = searchPaths.data();
        desc.searchPathCount = static_cast<SlangInt>(searchPaths.size());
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
            CompileVariant(*global.get(), desc, declaration.source, variant, targets, compiled,
                           &declaration);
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
        if (options.spirv && symbols)
        {
            compiled.compilerOptionFields.push_back("spirv-omit-debug-local-opnames");
            for (auto& entry : compiled.entries)
            {
                if (entry.key.profile == shader::TargetProfile::VulkanSpirv16)
                {
                    RemoveSpirvDebugLocalNames(entry.code);
                }
            }
        }
        for (const auto& target : targets)
        {
            if (target.emit)
            {
                compiled.compilerOptionFields.push_back(target.profile);
                if (declaration.bindless)
                {
                    compiled.compilerOptionFields.push_back(target.bindingOptions);
                }
            }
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
            ConfigureDxc(*global.get(), {});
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
                       targets, compiled, nullptr,
                       "[shader(\"compute\")]\n[numthreads(1,1,1)]\nvoid checkProfile() {}");
    }
}
