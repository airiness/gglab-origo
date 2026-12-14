#pragma once

#include "PreparedSceneView.h"
#include "ScenePasses.h"

namespace origo::render::detail
{
    struct FixedGeometryWork
    {
        rhi::ComputePipelineHandle clear;
        rhi::ComputePipelineHandle generate;
        [[nodiscard]] rendergraph::BufferVersion
        AddPasses(rendergraph::Graph& graph, ScenePasses& passes, const PreparedSceneView& view,
                  uint64_t bytes, bool frustumCulling) const;
    };
}
