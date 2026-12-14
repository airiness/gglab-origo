#pragma once

#include "SceneFrameStorage.h"
#include "SceneReadback.h"

namespace origo::render::detail
{
    struct SceneProbeQuery
    {
        uint32_t instanceSlot;
        uint32_t sectionIndex;
    };

    [[nodiscard]] std::optional<rhi::RhiError>
    AddSceneProbes(SceneReadbackCopies& copies, rendergraph::Graph& graph,
                   std::vector<rendergraph::ImportBinding>& imports, ScenePasses& passes,
                   rhi::Device& device, rhi::ComputePipelineHandle pipeline,
                   const SceneRootBinding& binding,
                   const std::array<rendergraph::BufferVersion, kSceneTables.size()>& versions,
                   const SceneTableViews& views, std::span<const SceneProbeQuery> queries);
}
