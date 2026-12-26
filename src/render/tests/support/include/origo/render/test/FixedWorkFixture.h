#pragma once

#include <origo/render/SceneSession.h>

#include <filesystem>
#include <functional>
#include <memory>

namespace origo::render::test
{
    struct RetainedWorkList;
    struct ConsumptionInputs;
    class WorkEvidence;
    class WorkPrograms;

    struct WorkReservation
    {
        uint32_t decision;
        uint32_t reservationBase;
        uint32_t requestedSections;
        uint32_t writtenSections;
    };

    // Evidence is paired by receipt after Poll. Ordinary results carry no slot decisions.
    struct ObservedWork
    {
        struct Compact : GeometryWorkStatistics
        {
            std::vector<GeometryWorkItem> list;
        };

        ScenePublishReceipt publication;
        SceneViewDesc view;
        glm::mat4 worldToClip;
        std::vector<GeometryWorkItem> fixed;
        std::optional<Compact> compact;
        std::vector<WorkReservation> reservations;
        std::vector<GeometryWorkCheck> checks;
        std::vector<uint32_t> loads;
    };

    void CheckLoadCounts(const ObservedWork& observation);

    enum class ConsumptionFault : uint32_t
    {
        None,
        DirectoryGeneration,
        InvalidAddress,
        DirectoryOverlap,
        PositionRange,
        SectionRange,
        ExtraLoad,
        DuplicateLoad
    };

    enum class FixedWorkMode
    {
        All,
        Frustum,
        Fallbacks,
        TopFirst,
        CompareAll,
        CompareFrustum
    };

    constexpr bool ComparesCompact(FixedWorkMode mode)
    {
        return mode == FixedWorkMode::CompareAll || mode == FixedWorkMode::CompareFrustum;
    }

    struct CompactOptions
    {
        std::optional<uint32_t> capacity;
        bool record = false;
        bool guard = false;
        std::optional<uint32_t> invalidSlot;
        std::shared_ptr<RetainedWorkList> retained;
        bool preserve = false;
        bool consume = false;
        bool traceLoads = false;
        ConsumptionFault fault = ConsumptionFault::None;
    };

    // Retain the identity and inputs for deferred checks without holding Scene Color.
    struct FixedWorkSubmission
    {
        ScenePublishReceipt publication;
        SceneRasterStats raster;
        SceneViewDesc view;
        FixedWorkMode mode;
        uint32_t maps;
        uint32_t instances;
        CompactOptions options;
        std::shared_ptr<const WorkEvidence> inspection;
        std::shared_ptr<const ConsumptionInputs> inputs;
    };

    struct FixedWorkFrame
    {
        SceneViewDesc view;
        uint32_t instanceCapacity;
        uint64_t directDraws;
        std::span<const GeometryWorkItem> items;
        std::span<const SceneProbeRequest> probes{};
    };

    void CheckStatisticsGraph(const SceneViewReceipt& frame, uint32_t instances, uint32_t maps,
                              uint32_t capacity);
    void CheckDetailedGraph(const SceneViewReceipt& frame, uint32_t instances, uint32_t maps,
                            uint32_t capacity);

    // Challenge a copy-free recording or a normal Detailed delivery, never an observation plan.
    void CheckDetailedMutations(SceneViewReceipt frame, uint32_t instances, uint32_t maps,
                                uint32_t capacity);

    // Settle real GPU work before propagating a failed assertion, even without test kernels.
    void RunWorkSession(rhi::Device& device, RenderScene& scene,
                        const SceneShaderArtifacts& shaders, uint64_t geometryBytes,
                        GeometryWorkBudget budget, const std::function<void(SceneSession&)>& check);

    // Tests can substitute instrumented kernels. The session still owns every submission.
    class FixedWorkFixture
    {
    public:
        FixedWorkFixture(rhi::Device& device, const std::filesystem::path& directory);

        ~FixedWorkFixture();

        void Run(RenderScene& scene, const SceneShaderArtifacts& shaders, uint64_t geometryBytes,
                 GeometryWorkBudget budget, const std::function<void(SceneSession&)>& check) const
        {
            RunWorkSession(m_Device, scene, shaders, geometryBytes, budget, check);
        }

        [[nodiscard]] std::variant<SceneViewReceipt, SceneSessionError>
        Submit(SceneSession& session, const SceneViewRequest& request,
               FixedWorkMode mode = FixedWorkMode::All, CompactOptions options = {},
               std::shared_ptr<const WorkEvidence>* inspection = nullptr) const;

        [[nodiscard]] std::shared_ptr<RetainedWorkList> CreateList(uint32_t entries) const;
        [[nodiscard]] FixedWorkSubmission
        SubmitFrame(SceneSession& session, const SceneViewDesc& view, uint32_t capacity,
                    uint32_t maps, uint64_t draws, FixedWorkMode mode,
                    std::span<const SceneProbeRequest> probes = {},
                    CompactOptions options = {}) const;
        [[nodiscard]] std::vector<ObservedWork>
        Collect(SceneSession& session, std::span<const FixedWorkSubmission> submissions,
                std::span<const SceneProbeRequest> probes = {}) const;

        [[nodiscard]] ObservedWork Observe(SceneSession& session, const SceneViewDesc& view,
                                           uint32_t instances, uint32_t maps, uint32_t draws,
                                           FixedWorkMode mode, CompactOptions options = {}) const;
        void CheckFrame(SceneSession& session, const FixedWorkFrame& expected,
                        FixedWorkMode mode = FixedWorkMode::All) const;
        GeometryWorkStatistics CheckStatistics(SceneSession& session, const SceneViewDesc& view,
                                               GeometryWorkRequest request = {},
                                               std::span<const uint32_t> fallbacks = {}) const;

    private:
        rhi::Device& m_Device;
        std::unique_ptr<WorkPrograms> m_Programs;
    };
}
