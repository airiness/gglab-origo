#pragma once

#include "SceneFrameStorage.h"
#include "SceneGeometry.h"

#include <deque>

namespace origo::render::detail
{
    struct SceneProbeQuery
    {
        uint32_t instanceSlot;
        uint32_t sectionIndex;
    };

    struct GeometryProbe
    {
        rhi::ComputePipelineHandle pipeline;
        SceneProbeQuery query;

        void AddPass(rendergraph::Graph& graph, std::vector<rendergraph::PassCallback>& callbacks,
                     std::vector<rendergraph::CaptureRequest>& captures,
                     const SceneRootBinding& binding, rendergraph::BufferVersion constants,
                     const std::array<rendergraph::BufferVersion, kSceneTables.size()>& versions,
                     const SceneTableViews& views, GeometrySource geometry) const;
    };

    struct SceneProbeReadbacks
    {
        std::vector<rhi::OwnedBuffer> buffers;
        std::vector<rendergraph::RecordedReadback> records;
    };

    class SceneProbe
    {
    public:
        SceneProbe() = default;
        SceneProbe(const SceneProbe&) = delete;
        SceneProbe& operator=(const SceneProbe&) = delete;
        SceneProbe(SceneProbe&&) = delete;
        SceneProbe& operator=(SceneProbe&&) = delete;

        // Call once per graph build. Keep queries valid through any recording attempt.
        [[nodiscard]] std::optional<rhi::RhiError>
        AddPasses(rendergraph::Graph& graph, std::vector<rendergraph::ImportBinding>& imports,
                  std::vector<rendergraph::PassCallback>& callbacks, rhi::Device& device,
                  rhi::ComputePipelineHandle pipeline, const SceneRootBinding& binding,
                  const std::array<rendergraph::BufferVersion, kSceneTables.size()>& versions,
                  const SceneTableViews& views, std::span<const SceneProbeQuery> queries);

        // Transfer the buffer owners after submission to keep the recorded readbacks alive.
        void TransferBuffers(std::vector<rhi::OwnedBuffer>& buffers) noexcept;

    private:
        std::vector<rhi::OwnedBuffer> m_Buffers;
        // Import bindings refer to these owners through recording and batch settlement.
        std::deque<rendergraph::ImportedResource> m_Imports;
    };
}
