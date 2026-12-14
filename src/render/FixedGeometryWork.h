#pragma once

#include "PreparedSceneView.h"
#include "SceneReadback.h"

namespace origo::render::detail
{
    struct FixedGeometryWork
    {
        rhi::ComputePipelineHandle clear;
        rhi::ComputePipelineHandle generate;
        bool readback = false;
        bool frustumCulling = false;

        // The scene table plan already bounds this entire view and both dispatches.
        [[nodiscard]] static constexpr uint64_t GetSizeBytes(uint32_t materialMapCapacity)
        {
            static_assert(sizeof(SceneAbi::WorkItem) == sizeof(SceneAbi::MaterialMapRecord));
            return uint64_t{materialMapCapacity} * sizeof(SceneAbi::WorkItem);
        }

        [[nodiscard]] std::optional<rhi::RhiError>
        AddPasses(rendergraph::Graph& graph, std::vector<rendergraph::ImportBinding>& imports,
                  ScenePasses& passes, SceneReadbackCopies& copies, rhi::Device& device,
                  const PreparedSceneView& view) const;
    };
}
