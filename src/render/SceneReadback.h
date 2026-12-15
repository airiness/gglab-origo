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

    class CompactWorkInspection;
    struct WorkConsumptionResult;

    struct GeometryWorkReadbacks
    {
        std::optional<SceneReadback> fixed;
        std::optional<SceneReadback> list;
        std::optional<SceneReadback> counts;
        std::optional<SceneReadback> bucket;
        std::optional<SceneReadback> diagnostics;
        std::optional<SceneReadback> instanceData;
        std::shared_ptr<CompactWorkInspection> inspection;
        std::optional<SceneReadback> checks;
        std::optional<SceneReadback> loads;
        std::shared_ptr<WorkConsumptionResult> consumption;

        [[nodiscard]] auto Targets()
        {
            return std::array{&fixed,       &list,         &counts, &bucket,
                              &diagnostics, &instanceData, &checks, &loads};
        }
    };

    // Probes are indexed by query. Work copies form a single observation.
    struct SceneReadbacks
    {
        std::vector<SceneReadback> probes;
        GeometryWorkReadbacks work;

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
