#pragma once

#include "ScenePasses.h"

#include <origo/render/RenderScene.h>

#include <deque>

namespace origo::render::detail
{
    struct SceneReadback
    {
        rendergraph::ResourceIndex resource;
        rhi::OwnedBuffer buffer;
        uint64_t sizeBytes;
        std::optional<rhi::ReadbackRecord> record;
    };

    // The probe vector is indexed by query. The fixed reference has its own destination.
    struct SceneReadbacks
    {
        std::vector<SceneReadback> probes;
        std::optional<SceneReadback> fixed;

        // Missing or invalid targets retain their owner but no record. An unclaimed record
        // is reported separately so unrelated destinations can still be delivered.
        [[nodiscard]] std::optional<SceneError>
        Route(std::span<const rendergraph::RecordedReadback> records) noexcept;
    };

    class SceneReadbackCopies
    {
    public:
        [[nodiscard]] std::variant<SceneReadback, rhi::RhiError>
        Add(rendergraph::Graph& graph, std::vector<rendergraph::ImportBinding>& imports,
            ScenePasses& passes, rhi::Device& device, rendergraph::BufferVersion output,
            uint64_t sizeBytes, const char* name, const char* copyName);

        SceneReadbacks destinations;

    private:
        // Graph import bindings borrow these stable addresses through batch settlement.
        std::deque<rendergraph::ImportedResource> m_Imports;
    };
}
