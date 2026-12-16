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

    [[nodiscard]] std::vector<rendergraph::BufferVersion>
    AddSceneProbes(rendergraph::Graph& graph, std::vector<rendergraph::ImportBinding>& imports,
                   ScenePasses& passes, rhi::ComputePipelineHandle pipeline,
                   const SceneRootBinding& binding, const SceneTableVersions& versions,
                   std::span<const SceneProbeQuery> queries);

    [[nodiscard]] std::optional<rhi::RhiError>
    AddProbeReadbacks(SceneReadbackCopies& copies, rendergraph::Graph& graph,
                      std::vector<rendergraph::ImportBinding>& imports, ScenePasses& passes,
                      rhi::Device& device, std::span<const rendergraph::BufferVersion> sources);
}
