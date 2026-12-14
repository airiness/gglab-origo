#pragma once

#include "SceneFrameStorage.h"
#include "SceneGeometry.h"
#include "SceneProbe.h"
#include "shaders/GeometryProbeLayout.h"

namespace origo::render::test
{
    struct GeometryProbe
    {
        rhi::ComputePipelineHandle pipeline;
        detail::SceneProbeQuery query;

        [[nodiscard]] rendergraph::CaptureRequest
        AddPass(rendergraph::Graph& graph, detail::ScenePasses& passes,
                const detail::SceneRootBinding& binding, rendergraph::BufferVersion constants,
                const std::array<rendergraph::BufferVersion, detail::kSceneTables.size()>& versions,
                const detail::SceneTableViews& views, detail::GeometrySource geometry) const;
    };
}
