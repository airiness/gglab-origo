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

    // An isolated comparison can keep a defined list across completed submissions.
    struct RetainedWorkList
    {
        RetainedWorkList(rhi::BufferDesc description, rhi::OwnedBuffer owned)
            : desc(description), buffer(std::move(owned)), state(buffer.GetHandle())
        {
        }
        rhi::BufferDesc desc;
        rhi::OwnedBuffer buffer;
        rendergraph::ImportedResource state;
    };

    struct GeometryWork
    {
        FixedGeometryWork fixed;
        std::optional<CompactWorkPrograms> compact;
        std::optional<uint32_t> capacity;
        bool recordReservations = false;
        bool guard = false;
        std::optional<uint32_t> invalidSlot;
        std::shared_ptr<RetainedWorkList> retained;
        bool frustumCulling = false;
        bool readback = false;
        GeometryWorkPlan plan{};

        [[nodiscard]] std::optional<rhi::RhiError>
        AddPasses(rendergraph::Graph& graph, std::vector<rendergraph::ImportBinding>& imports,
                  ScenePasses& passes, SceneReadbackCopies& copies, rhi::Device& device,
                  const PreparedSceneView& view) const;
    };
}
