#pragma once

#include "GeometryWork.h"

#include <origo/render/SceneShaderArtifacts.h>

namespace origo::render::detail
{
    struct MeshPrograms
    {
        rhi::OwnedComputePipeline clearGroups;
        rhi::OwnedComputePipeline expandGroups;
        rhi::OwnedComputePipeline finalizeDraw;
        rhi::OwnedMeshPipeline visibility;
        rhi::OwnedGraphicsPipeline resolve;

        [[nodiscard]] std::optional<rhi::RhiError> CreateRaster(rhi::Device& device,
                                                                const SceneMeshShaders& shaders);
    };

    struct MeshDemand
    {
        uint64_t sections = 0;
        uint64_t groups = 0;
        void Include(std::span<const GeometrySection> input);
    };

    struct MeshPlan
    {
        uint32_t groupCapacity;
        bool mayTruncate;
    };

    [[nodiscard]] std::optional<GeometryWorkError>
    CheckMeshShader(const rhi::MeshShaderLimits& limits);
    [[nodiscard]] std::variant<MeshPlan, GeometryWorkError>
    PlanMeshWork(MeshDemand demand, const GeometryWorkPlan& work, rhi::Extent2D extent,
                 const rhi::MeshShaderLimits& mesh, uint32_t computeGroupsX,
                 uint64_t maxBufferBytes, uint64_t maxStorageRangeBytes);

    struct MeshBuffer
    {
        rendergraph::BufferVersion version;
        rhi::BufferRange range;
    };

    // A batch never leaves the graph and prepared view that produced its compact list.
    struct MeshDrawBatch
    {
        MeshBuffer items;
        MeshBuffer bucket;
        MeshBuffer groups;
        MeshBuffer header;
        MeshBuffer arguments;
        GeometrySource geometry;
        uint32_t capacity;
        uint32_t groupCapacity;
        const rendergraph::Graph& graph;
        const PreparedSceneView& view;
    };

    [[nodiscard]] MeshDrawBatch
    AddMeshPasses(rendergraph::Graph& graph, ScenePasses& passes, const PreparedSceneView& view,
                  const GeometrySource& geometry, const WorkCopySources& sources,
                  const GeometryWorkPlan& work, const MeshPlan& plan, const MeshPrograms& programs);

    void AddMeshDraw(rendergraph::Graph& graph, ScenePasses& passes, rendergraph::PassHandle pass,
                     rendergraph::AccessToken color, const PreparedSceneView& view,
                     const MeshDrawBatch& batch, rhi::MeshPipelineHandle pipeline);
}
