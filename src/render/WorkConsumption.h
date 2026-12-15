#pragma once

#include "GeometryWorkPlan.h"
#include "PreparedSceneView.h"
#include "SceneGeometry.h"

namespace origo::render::detail
{
    // The bucket counts WorkItem elements from byte zero of this list, not instances or draws.
    // These graph-local versions travel together from Finalize to one view's consumer.
    struct CompactWorkBatch
    {
        const GeometryWorkPlan& plan;
        rendergraph::BufferVersion list;
        rendergraph::BufferVersion bucket;
        rendergraph::BufferVersion diagnostics;
    };

    struct ConsumedWork
    {
        rendergraph::BufferVersion checks;
        std::optional<rendergraph::BufferVersion> itemData;
        rendergraph::BufferVersion diagnostics;
    };

    struct WorkConsumer
    {
        rhi::ComputePipelineHandle clear;
        rhi::ComputePipelineHandle consume;
        uint32_t itemStrideBytes = 0;
        uint32_t parameter = 0;

        [[nodiscard]] ConsumedWork AddPasses(rendergraph::Graph& graph, ScenePasses& passes,
                                             const PreparedSceneView& view,
                                             const std::optional<GeometrySource>& geometry,
                                             const CompactWorkBatch& batch) const;
    };
}
