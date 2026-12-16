#pragma once

#include "PreparedSceneView.h"
#include "SceneGeometry.h"
#include "SceneProbe.h"
#include "shaders/GeometryProbeLayout.h"

namespace origo::render::test
{
    struct GeometryProbe
    {
        rhi::ComputePipelineHandle pipeline;
        detail::SceneProbeQuery query;

        [[nodiscard]] rendergraph::CaptureRequest AddPass(rendergraph::Graph& graph,
                                                          detail::ScenePasses& passes,
                                                          const detail::PreparedSceneView& view,
                                                          detail::GeometrySource geometry) const;
    };
}
