#pragma once

#include "ScenePasses.h"
#include "GeometryWorkPlan.h"

#include <origo/render/SceneSubmission.h>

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

    [[nodiscard]] std::variant<rhi::ReadbackBufferMapping, SceneSessionError>
    MapSceneObservation(rhi::Device& device, const SceneReadback& read, uint64_t expectedBytes,
                        std::string_view workResource = {});

    class CompactWorkInspection;

    struct WorkCopySources
    {
        // Shader views used exclusively by the fixed reference and consumption passes.
        uint64_t detailedViews = 0;
        std::optional<rendergraph::BufferVersion> fixed;
        std::optional<rendergraph::BufferVersion> list;
        std::optional<rendergraph::BufferVersion> counts;
        std::optional<rendergraph::BufferVersion> bucket;
        std::optional<rendergraph::BufferVersion> diagnostics;
        std::optional<rendergraph::BufferVersion> instanceData;
        std::optional<rendergraph::BufferVersion> checks;
        std::optional<rendergraph::BufferVersion> itemData;
        std::optional<rendergraph::AccessToken> appendCounts;
        std::optional<rendergraph::CaptureRequest> countsInput;
        std::optional<rendergraph::CaptureRequest> bucketOutput;
    };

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
        std::optional<SceneReadback> itemData;
    };

    // A single role binds the final graph version, planned copy range and delivery target.
    // Keep the mapping static so routing after enqueue never needs storage or allocations.
    struct WorkReadback
    {
        const char* name;
        std::optional<rendergraph::BufferVersion> WorkCopySources::* source;
        uint64_t GeometryWorkPlan::* bytes;
        std::optional<SceneReadback> GeometryWorkReadbacks::* target;
        const char* bufferName;
        const char* passName;
    };

    inline constexpr std::array kWorkReadbacks{
        WorkReadback{"fixed", &WorkCopySources::fixed, &GeometryWorkPlan::fixedCopyBytes,
                     &GeometryWorkReadbacks::fixed, "Fixed work readback", "Copy fixed work"},
        WorkReadback{"list", &WorkCopySources::list, &GeometryWorkPlan::listCopyBytes,
                     &GeometryWorkReadbacks::list, "Compact work readback", "Copy compact work"},
        WorkReadback{"counts", &WorkCopySources::counts, &GeometryWorkPlan::countsBytes,
                     &GeometryWorkReadbacks::counts, "Work counts readback", "Copy work counts"},
        WorkReadback{"bucket", &WorkCopySources::bucket, &GeometryWorkPlan::bucketBytes,
                     &GeometryWorkReadbacks::bucket, "Work bucket readback", "Copy work bucket"},
        WorkReadback{"diagnostics", &WorkCopySources::diagnostics,
                     &GeometryWorkPlan::diagnosticsBytes, &GeometryWorkReadbacks::diagnostics,
                     "Work diagnostics readback", "Copy work diagnostics"},
        WorkReadback{"instanceData", &WorkCopySources::instanceData,
                     &GeometryWorkPlan::instanceDataBytes, &GeometryWorkReadbacks::instanceData,
                     "Work instance data readback", "Copy work instance data"},
        WorkReadback{"checks", &WorkCopySources::checks, &GeometryWorkPlan::checkCopyBytes,
                     &GeometryWorkReadbacks::checks, "Work checks readback", "Copy work checks"},
        WorkReadback{"itemData", &WorkCopySources::itemData, &GeometryWorkPlan::itemDataBytes,
                     &GeometryWorkReadbacks::itemData, "Work item data readback",
                     "Copy work item data"}};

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
