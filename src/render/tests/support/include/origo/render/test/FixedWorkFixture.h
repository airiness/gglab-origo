#pragma once

#include <origo/render/SceneSession.h>
#include <origo/rhi/Pipeline.h>

#include <filesystem>
#include <functional>

namespace origo::render::test
{
    struct RetainedWorkList;
    class AppendInspection;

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
        std::shared_ptr<const AppendInspection> inspection;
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

    // Only tests load the fixed reference programs. The session still owns every submission.
    class FixedWorkFixture
    {
    public:
        FixedWorkFixture(rhi::Device& device, const std::filesystem::path& directory);

        // Real GPU checks must settle the session before propagating a failed assertion.
        void Run(RenderScene& scene, const SceneShaderArtifacts& shaders, uint64_t geometryBytes,
                 GeometryWorkBudget budget, const std::function<void(SceneSession&)>& check) const;

        [[nodiscard]] std::variant<SceneViewReceipt, SceneSessionError>
        Submit(SceneSession& session, const SceneViewRequest& request,
               FixedWorkMode mode = FixedWorkMode::All, CompactOptions options = {},
               std::shared_ptr<const AppendInspection>* inspection = nullptr) const;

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
        rhi::OwnedComputePipeline m_Clear;
        rhi::OwnedComputePipeline m_Build;
        rhi::OwnedComputePipeline m_Fallbacks;
        rhi::OwnedComputePipeline m_TopFirst;
        rhi::OwnedComputePipeline m_ClearCompact;
        rhi::OwnedComputePipeline m_ClearRecorded;
        rhi::OwnedComputePipeline m_Preserve;
        rhi::OwnedComputePipeline m_Record;
    };
}
