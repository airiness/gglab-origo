#pragma once

#include "SceneGpu.h"

#include <origo/core/Require.h>
#include <origo/rhi/test/TestDevice.h>

#include <filesystem>
#include <format>
#include <iostream>

namespace origo::render::test::mesh
{
    namespace rg = rendergraph;
    namespace fs = std::filesystem;
    using core::Require;

    constexpr SceneDesc kScene{2, 1, 2, 12};
    constexpr uint32_t kSide = 64;
    constexpr uint32_t kBytes = 4096;
    constexpr rhi::BindlessDesc kHeap{256, 8, true};
    constexpr rhi::MeshShaderLimits kLimits{{128, 128, 128},       128,     256, 256, 32768, 16384,
                                            {65535, 65535, 65535}, 1u << 22};

    template <typename T, typename... Errors> T Take(std::variant<T, Errors...> value)
    {
        if (auto* ok = std::get_if<T>(&value))
        {
            return std::move(*ok);
        }
        if constexpr ((std::is_same_v<Errors, rhi::RhiError> || ...))
        {
            if (const auto* e = std::get_if<rhi::RhiError>(&value))
            {
                throw std::runtime_error(rhi::FormatError(*e));
            }
        }
        if constexpr ((std::is_same_v<Errors, rg::GraphDiagnostic> || ...))
        {
            if (const auto* e = std::get_if<rg::GraphDiagnostic>(&value))
            {
                throw std::runtime_error(std::format("Graph error {} in pass {}", int(e->code),
                                                     e->pass.value_or(SIZE_MAX)));
            }
        }
        if constexpr ((std::is_same_v<Errors, rg::CaptureDiagnostic> || ...))
        {
            if (const auto* e = std::get_if<rg::CaptureDiagnostic>(&value))
            {
                throw std::runtime_error(
                    std::format("Capture error {} in request {}", int(e->code), e->request));
            }
        }
        if constexpr ((std::is_same_v<Errors, SceneError> || ...))
        {
            if (const auto* e = std::get_if<SceneError>(&value))
            {
                throw std::runtime_error(std::format("{}: {}", e->operation, e->field));
            }
        }
        throw std::runtime_error(
            std::format("Mesh test operation failed, result {}", value.index()));
    }

    // The CPU and device paths use the same public scene edits and independent checks.
    struct EvidenceScene
    {
        explicit EvidenceScene(SceneDesc desc = kScene) : limits(desc) {}

        SceneDesc limits;
        RenderScene scene = Take(RenderScene::Create(limits));
        MaterialId red = Take(scene.CreateMaterial({{1, 0, 0, 1}}));
        MaterialId green = Take(scene.CreateMaterial({{0, 1, 0, 1}}));
        GeometryId geometry;
        InstanceId a;
        SceneViewDesc view{.extent = {kSide, kSide}, .clearColor = {0, 0, 1, 1}};
    };

    struct Cubes : EvidenceScene
    {
        static constexpr uint32_t kSections = 12;
        static constexpr uint32_t kGroups = 12;
        InstanceId b;
        Cubes();
        void Place(float left, float right);
    };

    struct MixedSections : EvidenceScene
    {
        static constexpr uint32_t kSections = 3;
        static constexpr uint32_t kGroups = 5;
        explicit MixedSections(bool dynamic = false);
        std::optional<GeometryId> alternate;
    };

    void CheckMixedBudget(const SceneShaderArtifacts& shaders);
    void RunMixed(rhi::Device& device, const SceneShaderArtifacts& shaders, const fs::path& probes,
                  const fs::path& output, rhi::test::TestDevice* script,
                  rhi::MeshPipelineHandle marker);
    void RunDynamic(rhi::Device& device, const SceneShaderArtifacts& shaders,
                    const fs::path& probes, const fs::path& output, rhi::test::TestDevice* script,
                    rhi::MeshPipelineHandle marker);

    void SavePublicGraph(const fs::path& directory, const SceneGraphDiagnostics& diagnostics,
                         const ScenePublishReceipt& publication, uint64_t execution);
    std::vector<std::byte> SubmitPublicFrame(rhi::Device& device, SceneSession& session,
                                             rg::ExecutionIds& ids, const MixedSections& sample,
                                             rhi::test::TestDevice* script, const fs::path& root,
                                             std::string_view name, uint32_t capacity, bool observe,
                                             bool direct);

    struct MarkerInputs
    {
        rg::BufferVersion arguments, items, bucket, groups, header;
    };
    rhi::OwnedMeshPipeline MarkerPipeline(rhi::Device& device, const fs::path& probes);
    void AddMarkers(rg::Graph& graph, detail::ScenePasses& passes, const MarkerInputs& inputs,
                    uint32_t capacity, uint32_t groups, rhi::MeshPipelineHandle pipeline);
    void CheckBindings(const SceneGraphDiagnostics& snapshot, uint32_t capacity, uint32_t groups,
                       bool submitted = true, bool marked = false);
    void CheckBindingFaults(const SceneGraphDiagnostics& snapshot);
    void CheckGraphFaults(rhi::Device& device, const SceneShaderArtifacts& shaders);
    rhi::OwnedGraphicsPipeline LinearColor(rhi::Device& device, const fs::path& probes);
    void RunEvidence(rhi::Device& device, const SceneShaderArtifacts& shaders,
                     const fs::path& probes, const fs::path& output, rhi::test::TestDevice* script,
                     std::optional<rhi::MeshPipelineHandle> marker = {});
    void Qualify(rhi::Device& device, const fs::path& programs, const fs::path& probes,
                 const fs::path& output, rhi::test::TestDevice* script);
    void Save(const fs::path& path, std::span<const std::byte> bytes);
    std::vector<std::byte> ReadColor(rhi::Device& device, detail::SceneColorStorage& color,
                                     std::span<const std::byte> program,
                                     rhi::test::TestDevice* script, const fs::path& directory);
    void Complete(rhi::Device& device, rhi::SyncPoint point, rhi::test::TestDevice* script);
}
