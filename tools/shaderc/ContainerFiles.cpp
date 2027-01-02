#include "ContainerFiles.h"

#include <origo/core/BinaryFile.h>
#include <origo/shader/ShaderContainer.h>

#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

namespace origo::shaderc
{
    namespace fs = std::filesystem;

    namespace
    {
        constexpr std::uint32_t kFirstBlockSizeVersion = 2;

        std::string_view BindingName(shader::BindingStrategy binding)
        {
            switch (binding)
            {
            case shader::BindingStrategy::Default:
                return "default";
            case shader::BindingStrategy::VulkanMutableV1:
                return "vulkan-mutable-v1";
            case shader::BindingStrategy::D3d12DirectV1:
                return "d3d12-direct-v1";
            }
            throw std::logic_error("Unknown binding strategy in validated container");
        }
    }

    void WriteFile(const fs::path& path, std::string_view contents)
    {
        const auto temporary = fs::path(path).concat(L".tmp");
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        stream.exceptions(std::ios::badbit | std::ios::failbit);
        stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        stream.close();
        fs::rename(temporary, path);
    }

    void DumpContainer(const fs::path& path, const fs::path& extractDir)
    {
        using namespace shader;
        const auto loaded = core::ReadBinaryFile(path);
        if (std::holds_alternative<core::BinaryFileError>(loaded))
        {
            throw std::runtime_error("Cannot read file: " + path.string());
        }
        const auto& bytes = std::get<std::vector<std::byte>>(loaded);
        const auto parsed = ShaderContainer::Open(bytes);
        if (const auto* error = std::get_if<ContainerError>(&parsed))
        {
            throw std::runtime_error(std::string(DescribeContainerError(*error)));
        }
        const auto& container = std::get<ShaderContainer>(parsed);
        const auto identity = container.GetIdentity();
        const auto provenance = container.GetProvenance();
        std::cout << "Format version: " << container.GetVersion() << "\nProgram ID: 0x" << std::hex
                  << identity.programId << "\nLayout signature: 0x" << identity.layoutSignature
                  << "\nCompiler options hash: 0x" << provenance.compilerOptionsHash
                  << "\nSource hash: 0x" << provenance.sourceHash << std::dec
                  << "\nSlang: " << provenance.slangVersion << '\n';
        if (!provenance.dxcVersion.empty())
        {
            std::cout << "DXC: " << provenance.dxcVersion << '\n';
        }
        if (!extractDir.empty())
        {
            fs::create_directories(extractDir);
        }
        for (std::size_t index = 0; index < container.GetEntryCount(); ++index)
        {
            const auto entry = *container.GetEntry(index);
            const bool spirv = entry.key.profile == TargetProfile::VulkanSpirv16;
            const auto stage = entry.key.stage == ShaderStage::Compute  ? "compute"
                               : entry.key.stage == ShaderStage::Vertex ? "vertex"
                               : entry.key.stage == ShaderStage::Mesh   ? "mesh"
                                                                        : "fragment";
            std::cout << '[' << index << "] " << (spirv ? "spirv_1_6" : "sm_6_6")
                      << " binding=" << BindingName(entry.key.binding) << " variant=0x" << std::hex
                      << entry.key.variantId << std::dec << " stage=" << stage
                      << " entry=" << std::quoted(entry.entryPoint)
                      << " offset=" << (entry.bytecode.data() - bytes.data())
                      << " bytes=" << entry.bytecode.size();
            if (entry.key.stage == ShaderStage::Compute || entry.key.stage == ShaderStage::Mesh)
            {
                const auto [x, y, z] = entry.threadGroupSize;
                std::cout << " threads=(" << x << ", " << y << ", " << z << ')';
            }
            if (entry.key.stage == ShaderStage::Mesh)
            {
                std::cout << " maxVertices=" << entry.maxOutputVertices
                          << " maxPrimitives=" << entry.maxOutputPrimitives;
            }
            if (container.GetVersion() >= kFirstBlockSizeVersion)
            {
                std::cout << " passBytes=" << entry.passSizeBytes
                          << " pushBytes=" << entry.pushSizeBytes;
            }
            std::cout << '\n';
            if (!extractDir.empty())
            {
                const auto name = std::to_string(index) + (spirv ? ".spv" : ".dxil");
                WriteFile(extractDir / name, {reinterpret_cast<const char*>(entry.bytecode.data()),
                                              entry.bytecode.size()});
            }
        }
    }
}
