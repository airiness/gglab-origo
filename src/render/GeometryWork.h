#pragma once

#include "CompactWorkInspection.h"
#include "FixedGeometryWork.h"
#include "SceneReadback.h"
#include "WorkConsumption.h"

#include <origo/render/GeometryWorkTypes.h>

namespace origo::render::detail
{
    struct CompactListImport
    {
        rhi::BufferHandle handle;
        rhi::BufferDesc desc;
        std::shared_ptr<rendergraph::ImportedResource> state;
        bool initialize;
    };

    struct CompactGeometryWork
    {
        WorkKernel clear;
        WorkKernel append;
        rhi::ComputePipelineHandle finalize;
        std::optional<CompactListImport> list;
        std::shared_ptr<CompactWorkInspection> inspection;
    };

    struct GeometryWorkPrograms
    {
        WorkStages stages;
        std::optional<FixedGeometryWork> fixed;
        std::optional<CompactGeometryWork> compact;
        std::optional<WorkConsumer> consumer;

        [[nodiscard]] std::variant<GeometryWorkPlan, GeometryWorkError>
        Plan(GeometryWorkRequest request, const SceneDesc& scene, const SceneStorageLimits& limits,
             uint64_t maxBufferBytes) const;
    };

    struct WorkReadbackFailure
    {
        rhi::RhiError error;
        const WorkReadback& role;
    };

    // Graph construction uses only the request frozen in the validated plan.
    struct GeometryWork
    {
        GeometryWorkPrograms programs;
        GeometryWorkPlan plan;

        [[nodiscard]] WorkCopySources
        AddComputePasses(rendergraph::Graph& graph,
                         std::vector<rendergraph::ImportBinding>& imports, ScenePasses& passes,
                         const PreparedSceneView& view,
                         const std::optional<GeometrySource>& geometry) const;

        [[nodiscard]] std::optional<WorkReadbackFailure>
        AddReadbackPasses(rendergraph::Graph& graph,
                          std::vector<rendergraph::ImportBinding>& imports, ScenePasses& passes,
                          SceneReadbackCopies& copies, rhi::Device& device,
                          const WorkCopySources& sources) const;
    };
}
