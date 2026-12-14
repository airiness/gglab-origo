#pragma once

#include "PreparedSceneView.h"
#include "SceneReadback.h"

namespace origo::render::detail
{
    struct FixedGeometryWork
    {
        rhi::ComputePipelineHandle clear;
        rhi::ComputePipelineHandle generate;
        bool readback = true;

        [[nodiscard]] std::optional<rhi::RhiError>
        AddPasses(rendergraph::Graph& graph, std::vector<rendergraph::ImportBinding>& imports,
                  ScenePasses& passes, SceneReadbackCopies& copies, rhi::Device& device,
                  const PreparedSceneView& view) const;
    };
}
