#include "SceneTablePlan.h"

#include <SceneShaders/ClearSceneTable.h>
#include <SceneShaders/ProbeScene.h>
#include <SceneShaders/ScatterSceneTable.h>

#include <origo/shader/ShaderContainer.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
    using namespace origo::shader;
    using namespace origo::shader::ids::SceneShaders;

    static_assert(ProbeScene::kDefaultComputePassSizeBytes == 48);
    static_assert(ProbeScene::kDefaultComputePushSizeBytes == 16);
    static_assert(ClearSceneTable::kDefaultComputePushSizeBytes == 16);
    static_assert(ScatterSceneTable::kDefaultComputePushSizeBytes == 16);

    void CheckProgram(const std::filesystem::path& path, ShaderIdentity identity,
                      TargetProfile profile, BindingStrategy binding,
                      std::span<const uint64_t> variants, std::string_view entryPoint, bool table)
    {
        std::ifstream stream(path, std::ios::binary | std::ios::ate);
        const auto size = stream.tellg();
        if (size <= 0)
        {
            throw std::runtime_error("Missing shader artifact " + path.string());
        }
        std::vector<std::byte> bytes(static_cast<std::size_t>(size));
        stream.seekg(0);
        if (!stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))
        {
            throw std::runtime_error("Could not read shader artifact " + path.string());
        }
        const auto container = std::get<ShaderContainer>(ShaderContainer::Open(bytes));
        for (const auto variant : variants)
        {
            const auto entry = std::get<ShaderEntry>(
                container.FindEntry(identity, {profile, binding, variant, ShaderStage::Compute}));
            const auto group = entry.threadGroupSize;
            const bool groupMatches = table ? origo::render::detail::MatchesSceneTableGroup(group)
                                            : group == std::array{1u, 1u, 1u};
            if (entry.entryPoint != entryPoint || !groupMatches)
            {
                throw std::runtime_error("Reflection disagrees with the scene kernel " +
                                         path.string());
            }
        }
    }
}

int main(int argc, char** argv)
{
    try
    {
        if (argc != 3)
        {
            throw std::runtime_error("Expected the scene shader directory and target profile");
        }
        const std::filesystem::path directory(argv[1]);
        const bool spirv = std::string_view(argv[2]) == "spirv_1_6";
        const auto profile = spirv ? TargetProfile::VulkanSpirv16 : TargetProfile::D3d12Sm66;
        const auto binding =
            spirv ? BindingStrategy::VulkanMutableV1 : BindingStrategy::D3d12DirectV1;
        constexpr std::array clearVariants{
            ClearSceneTable::kDefaultVariantId, ClearSceneTable::kGeometryVariantId,
            ClearSceneTable::kMaterialVariantId, ClearSceneTable::kMaterialMapVariantId};
        constexpr std::array scatterVariants{
            ScatterSceneTable::kDefaultVariantId, ScatterSceneTable::kGeometryVariantId,
            ScatterSceneTable::kMaterialVariantId, ScatterSceneTable::kMaterialMapVariantId};
        constexpr std::array probeVariants{ProbeScene::kDefaultVariantId};
        CheckProgram(directory / "ClearSceneTable.orsc",
                     {ClearSceneTable::kProgramId, ClearSceneTable::kLayoutSignature}, profile,
                     binding, clearVariants, "clearSceneTable", true);
        CheckProgram(directory / "ScatterSceneTable.orsc",
                     {ScatterSceneTable::kProgramId, ScatterSceneTable::kLayoutSignature}, profile,
                     binding, scatterVariants, "scatterSceneTable", true);
        CheckProgram(directory / "ProbeScene.orsc",
                     {ProbeScene::kProgramId, ProbeScene::kLayoutSignature}, profile, binding,
                     probeVariants, "probeScene", false);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
