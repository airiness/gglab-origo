#pragma once

#include "MeshWork.h"

namespace origo::render::detail
{
    struct VisibilityOutputs
    {
        rendergraph::WriteResult<rendergraph::TextureRange> visibility;
        rendergraph::WriteResult<rendergraph::TextureRange> color;
    };

    // A null batch requests only clears when no section can be emitted.
    [[nodiscard]] VisibilityOutputs
    AddVisibilityPasses(rendergraph::Graph& graph, ScenePasses& passes,
                        const PreparedSceneView& view, const MeshDrawBatch* batch,
                        rhi::MeshPipelineHandle visibility, rhi::GraphicsPipelineHandle resolve,
                        rendergraph::TextureVersion target);
}
