#pragma once

#include "ViewerWork.h"

#include <origo/app/GraphCapture.h>
#include <origo/capture/EvidenceIndex.h>
#include <origo/capture/WorkObservation.h>
#include <origo/rhi/Swapchain.h>
#include <nlohmann/json_fwd.hpp>
#if ORIGO_VIEWER_PROFILING
#include <origo/app/ProfileProjection.h>
#endif

namespace origo::viewer
{
    struct OutputSubmission;
    uint64_t ObservationTime() noexcept;
    const char* DecisionName(capture::Decision decision) noexcept;
    const char* DeliveryName(capture::Delivery state);
    const char* PresentationName(capture::Presentation state);
    const char* AcquireName(const capture::Submission& row);
    [[nodiscard]] nlohmann::json DescribeSubmission(const capture::Submission& row);

    // In-flight records survive rolling index eviction. No native receipt enters the index.
    class WindowCapture
    {
    public:
        static constexpr size_t kHistoryRecords = 64;
        struct WorkHeader
        {
            rendergraph::VersionId version;
            std::array<uint32_t, 4> words;
        };
        struct WorkResource
        {
            render::WorkCaptureTarget target;
            rendergraph::PassIndex pass;
            WorkHeader first;
            std::optional<WorkHeader> after;
        };
        static constexpr size_t kHeaderBytes = sizeof(WorkHeader::words);
        // An in-place update needs independent storage on both sides of the dispatch.
        static constexpr rendergraph::CaptureBudget kResourceBudget{2, 2 * kHeaderBytes};
        explicit WindowCapture(const rhi::Queue& queue, size_t records = kHistoryRecords);
        [[nodiscard]] bool CanStartWork() const noexcept
        {
            return !m_Once || (m_Reported && m_Once->State() == capture::BatchState::Released);
        }
        [[nodiscard]] const auto& LastWork() const noexcept { return m_Once; }
        [[nodiscard]] capture::WorkObservation* ActiveWork() noexcept
        {
            return m_Once ? &*m_Once : nullptr;
        }
        [[nodiscard]] const auto& LastResource() const noexcept { return m_Resource; }
        [[nodiscard]] capture::HoldResult Hold(capture::GraphId id,
                                               capture::WorkRange range = {}) noexcept
        {
            return m_Index.Hold(id, range);
        }
        [[nodiscard]] capture::SnapshotReader Freeze(capture::HoldKey key) const noexcept
        {
            return m_Index.Freeze(key);
        }
        [[nodiscard]] bool Release(capture::HoldKey key) noexcept { return m_Index.Release(key); }
        using Record = capture::Submission;

        [[nodiscard]] const capture::EvidenceIndex& History() const noexcept { return m_Index; }
#if ORIGO_VIEWER_PROFILING
        void SyncProfile(const profiling::History& history) noexcept
        {
            m_Rejected += m_Profile.Sync(history);
        }
        [[nodiscard]] app::ProfileGap LastProfileGap() const noexcept
        {
            return m_Profile.LastGap();
        }
#endif
        [[nodiscard]] rendergraph::ExecutionIds& Ids() noexcept { return m_Ids; }
        void Begin(render::SceneExecution*& scene, rendergraph::ExecutionObservation*& output);
        [[nodiscard]] capture::WorkOffer
        InspectWork(const render::SceneSession& session, const render::SceneExecution& execution,
                    const render::SceneViewDesc& view,
                    std::optional<render::GeometryWorkRequest> base, bool locked) const;
        [[nodiscard]] capture::WorkObservation& StartWork(capture::WorkTarget target);
        [[nodiscard]] render::WorkCaptureRequest PrepareResource(render::WorkCaptureTarget target,
                                                                 rendergraph::CapturePool& pool);
        // Resolve the provisional upgrade before tracking the actual submission.
        void ResolveUpgrade(render::SceneViewReceipt& frame,
                            render::GeometryWorkRequest& actual) noexcept;
        void SubmissionFailed(const render::SceneExecution& execution,
                              render::SceneSessionErrorKind error) noexcept;
        void Settled(const render::SceneSettlement& settlement) noexcept;
        // The returned entry is borrowed until the next drain.
        const Record* Submitted(const render::SceneViewReceipt& frame,
                                const render::SceneExecution& execution,
                                const render::SceneOverrideEdit* edit = nullptr) noexcept;
        void Skipped(const render::ScenePublishReceipt& scene, rhi::AcquireStatus skip) noexcept;
        void Output(const OutputSubmission& output,
                    const rendergraph::ExecutionObservation& execution,
                    const rendergraph::TimingRequest* timing) noexcept;
        void Presented(const OutputSubmission& output) noexcept;
        void Work(const render::GeometryWorkResult& result) noexcept;
        void Timing(const rendergraph::GpuTimingResult& result, std::optional<double> ns) noexcept;
        void Report(bool closing = false);

        template <typename Receive> void Drain(Receive&& receive, bool closing = false)
        {
            for (auto& slot : m_Records)
            {
                if (slot && (closing || !slot->Pending()))
                {
                    receive(*slot);
                    slot.reset();
                }
            }
        }

        [[nodiscard]] size_t Rejected() const noexcept { return m_Rejected; }

    private:
        void ReadResource(capture::GraphId id) noexcept;
        [[nodiscard]] Record* Find(capture::Publication publication, rhi::SyncPoint point) noexcept;

        void Update(const Record& row,
                    std::optional<std::span<const capture::WorkItem>> prefix = {},
                    const capture::SceneResults* results = nullptr) noexcept;

        const rhi::Queue& m_Queue;
        rendergraph::ExecutionIds m_Ids;
        capture::EvidenceIndex m_Index;
#if ORIGO_VIEWER_PROFILING
        app::ProfileProjection m_Profile{m_Index};
#endif
        std::optional<capture::WorkObservation> m_Once;
        std::optional<render::WorkCaptureTarget> m_Target;
        std::optional<rendergraph::CaptureReadback> m_Ticket, m_AfterTicket;
        std::optional<WorkResource> m_Resource;
        bool m_Reported = false;
        std::optional<render::SceneExecution> m_Scene;
        std::optional<rendergraph::ExecutionObservation> m_Output;
        // Two timing pages per frame, Work groups, one presentation and one active view.
        static constexpr size_t kOutstanding = 2 * kFrameSlots + kViewerWorkGroups + 2;
        std::array<std::optional<Record>, kOutstanding> m_Records{};
        size_t m_Rejected = 0;
    };
}
