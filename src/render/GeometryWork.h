#pragma once

#include "CompactWorkInspection.h"
#include "FixedGeometryWork.h"
#include "SceneReadback.h"
#include "WorkConsumption.h"

#include <origo/render/SceneSession.h>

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
        rhi::ComputePipelineHandle clear;
        rhi::ComputePipelineHandle append;
        rhi::ComputePipelineHandle finalize;
        std::optional<CompactListImport> list;
        std::shared_ptr<CompactWorkInspection> inspection;
    };

    struct GeometryWork
    {
        WorkLayout layout;
        std::optional<FixedGeometryWork> fixed;
        std::optional<CompactGeometryWork> compact;
        std::optional<WorkConsumer> consumer;
        GeometryWorkRequest request;
        bool readback = false;
        GeometryWorkPlan plan{};

        [[nodiscard]] std::variant<GeometryWorkPlan, GeometryWorkError>
        Plan(const SceneDesc& scene, const SceneStorageLimits& limits,
             uint64_t maxBufferBytes) const;

        [[nodiscard]] std::optional<rhi::RhiError>
        AddPasses(rendergraph::Graph& graph, std::vector<rendergraph::ImportBinding>& imports,
                  ScenePasses& passes, SceneReadbackCopies& copies, rhi::Device& device,
                  const PreparedSceneView& view,
                  const std::optional<GeometrySource>& geometry) const;
    };
}
