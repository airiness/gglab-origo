#include "ContainerFiles.h"

#include <origo/shader/ShaderContainer.h>

#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace origo::shaderc
{
    namespace fs = std::filesystem;

    namespace
    {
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

    std::vector<std::byte> ReadFile(const fs::path& path)
    {
        std::ifstream stream(path, std::ios::binary | std::ios::ate);
        const auto size = static_cast<std::streamoff>(stream.tellg());
        if (size < 0 || size > (std::numeric_limits<std::streamsize>::max)() ||
            static_cast<std::uintmax_t>(size) > std::vector<std::byte>{}.max_size())
        {
            throw std::runtime_error("Cannot read file: " + path.string());
        }
        stream.seekg(0);
        std::vector<std::byte> bytes(static_cast<std::size_t>(size));
        if (size != 0 &&
            !stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))
        {
            throw std::runtime_error("Cannot read file: " + path.string());
        }
        return bytes;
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
        const auto bytes = ReadFile(path);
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
                                                                        : "fragment";
            std::cout << '[' << index << "] " << (spirv ? "spirv_1_6" : "sm_6_6")
                      << " binding=" << BindingName(entry.key.binding) << " variant=0x" << std::hex
                      << entry.key.variantId << std::dec << " stage=" << stage
                      << " entry=" << std::quoted(entry.entryPoint)
                      << " offset=" << (entry.bytecode.data() - bytes.data())
                      << " bytes=" << entry.bytecode.size();
            if (entry.key.stage == ShaderStage::Compute)
            {
                const auto [x, y, z] = entry.threadGroupSize;
                std::cout << " threads=(" << x << ", " << y << ", " << z << ')';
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
