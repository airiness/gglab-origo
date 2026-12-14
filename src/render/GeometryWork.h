#pragma once

#include "FixedGeometryWork.h"
#include "GeometryWorkPlan.h"
#include "SceneReadback.h"

namespace origo::render::detail
{
    struct CompactWorkPrograms
    {
        rhi::ComputePipelineHandle clear;
        rhi::ComputePipelineHandle append;
        rhi::ComputePipelineHandle finalize;
    };

    struct GeometryWork
    {
        FixedGeometryWork fixed;
        std::optional<CompactWorkPrograms> compact;
        bool frustumCulling = false;
        bool readback = false;
        GeometryWorkPlan plan{};

        [[nodiscard]] std::optional<rhi::RhiError>
        AddPasses(rendergraph::Graph& graph, std::vector<rendergraph::ImportBinding>& imports,
                  ScenePasses& passes, SceneReadbackCopies& copies, rhi::Device& device,
                  const PreparedSceneView& view) const;
    };
}
