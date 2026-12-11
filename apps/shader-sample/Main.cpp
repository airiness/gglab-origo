#include "ToolchainSample/DrawTriangle.h"
#include "ToolchainSample/WriteBuffer.h"

#include <origo/core/BinaryFile.h>
#include <origo/shader/ShaderContainer.h>

#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>

namespace
{
    using namespace origo::shader;
    namespace fs = std::filesystem;
    namespace Triangle = ids::ToolchainSample::DrawTriangle;
    namespace Buffer = ids::ToolchainSample::WriteBuffer;

    struct ExpectedEntry
    {
        std::uint64_t variantId;
        ShaderStage stage;
        std::string_view name;
        std::array<std::uint32_t, 3> groupSize{};
    };

    bool CheckProgram(const fs::path& path, ShaderIdentity identity,
                      std::span<const ExpectedEntry> expected, BindingStrategy spirvBinding,
                      BindingStrategy dxilBinding)
    {
        const auto loaded = origo::core::ReadBinaryFile(path);
        if (const auto* error = std::get_if<origo::core::BinaryFileError>(&loaded))
        {
            std::wcerr << (*error == origo::core::BinaryFileError::Open
                               ? L"Cannot open shader container: "
                               : L"Cannot read shader container: ")
                       << path.c_str() << L'\n';
            return false;
        }
        const auto parsed = ShaderContainer::Open(std::get<std::vector<std::byte>>(loaded));
        if (const auto* error = std::get_if<ContainerError>(&parsed))
        {
            std::cerr << DescribeContainerError(*error) << '\n';
            return false;
        }
        const auto& container = std::get<ShaderContainer>(parsed);
        constexpr TargetProfile profiles[]{
#if ORIGO_SHADER_SAMPLE_SPIRV
            TargetProfile::VulkanSpirv16,
#endif
#if ORIGO_SHADER_SAMPLE_DXIL
            TargetProfile::D3d12Sm66,
#endif
        };
        for (const auto profile : profiles)
        {
            for (const auto& item : expected)
            {
                const auto result = container.FindEntry(
                    identity,
                    {profile, profile == TargetProfile::VulkanSpirv16 ? spirvBinding : dxilBinding,
                     item.variantId, item.stage});
                if (const auto* error = std::get_if<ContainerError>(&result))
                {
                    std::cerr << DescribeContainerError(*error) << '\n';
                    return false;
                }
                const auto& entry = std::get<ShaderEntry>(result);
                if (entry.entryPoint != item.name || entry.threadGroupSize != item.groupSize)
                {
                    std::cerr << "Unexpected shader entry metadata\n";
                    return false;
                }
            }
        }
        return true;
    }
}

int wmain(int argc, wchar_t** argv)
{
    const auto compute = argc > 1 ? fs::path(argv[1])
                                  : fs::absolute(argv[0]).parent_path() / "shaders" /
                                        "ToolchainSample" / "WriteBuffer.orsc";
    constexpr ExpectedEntry computeEntries[]{
        {Buffer::kDefaultVariantId, ShaderStage::Compute, "writeBuffer", {4, 2, 1}},
        {Buffer::kBoostedVariantId, ShaderStage::Compute, "writeBuffer", {4, 2, 1}},
    };
    constexpr ExpectedEntry graphicsEntries[]{
        {Triangle::kDefaultVariantId, ShaderStage::Vertex, "drawTriangle"},
        {Triangle::kDefaultVariantId, ShaderStage::Fragment, "shadeTriangle"},
    };
    if (!CheckProgram(compute, {Buffer::kProgramId, Buffer::kLayoutSignature}, computeEntries,
                      BindingStrategy::VulkanMutableV1, BindingStrategy::D3d12DirectV1) ||
        !CheckProgram(compute.parent_path() / "DrawTriangle.orsc",
                      {Triangle::kProgramId, Triangle::kLayoutSignature}, graphicsEntries,
                      BindingStrategy::VulkanMutableV1, BindingStrategy::D3d12DirectV1))
    {
        return 1;
    }
    std::puts("writeBuffer (4, 2, 1): default, Boosted");
    std::puts("DrawTriangle: drawTriangle (vertex), shadeTriangle (fragment)");
}
