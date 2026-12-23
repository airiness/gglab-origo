#pragma once

#include "ViewerWork.h"

#include <origo/app/GraphCapture.h>
#include <origo/rhi/Swapchain.h>

namespace origo::viewer
{
    struct OutputSubmission;

    // Only outstanding operations and the current attempt. Settled values leave at the
    // next host boundary, independently of the Work and Profiler rolling histories.
    class WindowCapture
    {
    public:
        explicit WindowCapture(const rhi::Queue& queue);

        struct Record
        {
            capture::Submission submission;
            std::optional<rhi::AcquireStatus> skipped{};
        };

        [[nodiscard]] rendergraph::ExecutionIds& Ids() noexcept { return m_Ids; }
        void Begin(render::SceneExecution*& scene, rendergraph::ExecutionObservation*& output);
        void Submitted(const render::SceneViewReceipt& frame,
                       const render::SceneExecution& execution) noexcept;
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
                if (slot && (closing || !slot->submission.Pending()))
                {
                    receive(*slot);
                    slot.reset();
                }
            }
        }

        [[nodiscard]] size_t Rejected() const noexcept { return m_Rejected; }

    private:
        [[nodiscard]] Record* Find(capture::Publication publication, rhi::SyncPoint point) noexcept;

        const rhi::Queue& m_Queue;
        rendergraph::ExecutionIds m_Ids;
        std::optional<render::SceneExecution> m_Scene;
        std::optional<rendergraph::ExecutionObservation> m_Output;
        // Two timing pages per frame, Work groups, one presentation and one active view.
        static constexpr size_t kOutstanding = 2 * kFrameSlots + kViewerWorkGroups + 2;
        std::array<std::optional<Record>, kOutstanding> m_Records{};
        size_t m_Rejected = 0;
    };
}
