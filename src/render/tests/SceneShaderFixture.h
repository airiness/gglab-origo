#pragma once

#include <origo/core/BinaryFile.h>
#include <origo/render/SceneShaderArtifacts.h>

#include <origo/rhi/Device.h>

#include <array>
#include <deque>
#include <filesystem>
#include <stdexcept>
#include <utility>
#include <vector>

namespace origo::render::test
{
    inline rhi::OwnedGraphicsPipeline MakeColorPipeline(rhi::Device& device)
    {
        // The scripted backend validates recording and settlement, not shader bytecode.
        constexpr std::array<std::byte, sizeof(uint32_t)> code{};
        const auto stage = [&](rhi::ShaderStage type)
        {
            return rhi::PipelineShader{type,
                                       rhi::ShaderProfile::VulkanSpirv16,
                                       rhi::BindlessStrategy::VulkanMutableV1,
                                       "main",
                                       code,
                                       0,
                                       sizeof(uint32_t)};
        };
        return std::get<rhi::OwnedGraphicsPipeline>(device.CreateGraphicsPipeline(
            {stage(rhi::ShaderStage::Vertex), stage(rhi::ShaderStage::Fragment)}));
    }

    // The fixture owns the container bytes across copies and mutations of the borrowed sets.
    class SceneShaderFixture
    {
    public:
        explicit SceneShaderFixture(std::filesystem::path directory)
            : m_Directory(std::move(directory))
        {
        }

        SceneShaderArtifacts Metadata()
        {
            return {Load("ClearSceneTable.orsc"), Load("ScatterSceneTable.orsc"),
                    Load("ProbeScene.orsc")};
        }

        SceneShaderArtifacts Raster(SceneShaderArtifacts shaders)
        {
            shaders.geometry = Load("Geometry.orsc");
            shaders.composite = Load("Composite.orsc");
            shaders.clearGeometry = Load("ClearGeometry.orsc");
            return shaders;
        }

        SceneShaderArtifacts Compact(SceneShaderArtifacts shaders)
        {
            shaders.work = CompactWorkShaders{Load("ClearCompactWork.orsc"),
                                              Load("AppendWork.orsc"), Load("FinalizeWork.orsc")};
            return shaders;
        }

        SceneShaderArtifacts Mesh(SceneShaderArtifacts shaders)
        {
            shaders.mesh =
                SceneMeshShaders{Load("ClearMeshGroups.orsc"), Load("ExpandMeshGroups.orsc"),
                                 Load("FinalizeMeshDraw.orsc"), Load("MeshVisibility.orsc"),
                                 Load("ResolveVisibility.orsc")};
            return shaders;
        }

        SceneShaderArtifacts Detailed(SceneShaderArtifacts shaders,
                                      const std::filesystem::path& consumer = "ConsumeWork.orsc")
        {
            shaders.work.value().detailed =
                DetailedWorkShaders{Load("ClearFixedWork.orsc"), Load("BuildFixedWork.orsc"),
                                    Load("ClearWorkChecks.orsc"), Load(consumer)};
            return shaders;
        }

    private:
        std::span<const std::byte> Load(const std::filesystem::path& name)
        {
            const auto path = m_Directory / name;
            auto result = core::ReadBinaryFile(path);
            auto* bytes = std::get_if<std::vector<std::byte>>(&result);
            if (!bytes || bytes->empty())
            {
                throw std::runtime_error("Could not read scene shader: " + path.string());
            }
            return m_Containers.emplace_back(std::move(*bytes));
        }

        std::filesystem::path m_Directory;
        std::deque<std::vector<std::byte>> m_Containers;
    };
}
