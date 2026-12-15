#pragma once

#include "GeometryWorkPlan.h"
#include "PreparedSceneView.h"
#include "SceneGeometry.h"

#include <origo/render/SceneSession.h>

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
        std::optional<rendergraph::BufferVersion> loads;
        rendergraph::BufferVersion diagnostics;
    };

    // Private companion to an observation. Publication is set only after all mappings succeed.
    // A data failure retains the decoded group here instead of publishing partial success.
    struct WorkConsumptionResult
    {
        std::vector<SceneAbi::WorkCheck> checks;
        std::vector<std::byte> loads;
        std::optional<ScenePublishReceipt> publication;
        std::optional<GeometryWorkData> failed;
        std::optional<uint32_t> firstFailure;
    };

    struct WorkConsumer
    {
        rhi::ComputePipelineHandle clear;
        rhi::ComputePipelineHandle consume;
        std::shared_ptr<WorkConsumptionResult> result;
        ConsumptionInspectionLayout inspection;
        uint32_t inspectionParameter = 0;

        [[nodiscard]] ConsumedWork AddPasses(rendergraph::Graph& graph, ScenePasses& passes,
                                             const PreparedSceneView& view,
                                             const std::optional<GeometrySource>& geometry,
                                             const CompactWorkBatch& batch) const;
    };
}
