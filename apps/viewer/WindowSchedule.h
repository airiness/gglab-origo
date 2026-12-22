#pragma once

#include <origo/app/FramePacer.h>

namespace origo::viewer
{
    // A retry limits new work. A poll keeps existing work moving even without a frame.
    class WindowSchedule
    {
    public:
        enum class Preflight
        {
            Idle,
            Maintained,
            Ready
        };

        WindowSchedule(app::FramePacerDesc desc, uint32_t pollInterval)
            : m_Pacer(desc), m_PollInterval(pollInterval)
        {
        }

        [[nodiscard]] app::FramePlan Plan(app::FrameTime now, bool drawable,
                                          std::optional<app::FrameTime> cutoff) const
        {
            if (m_Poll && (!cutoff || *m_Poll < *cutoff))
            {
                cutoff = m_Poll;
            }
            return m_Pacer.Plan(now, {drawable, m_Retry, cutoff});
        }

        void Reset(app::FrameTime now) { m_Pacer.Reset(now); }

        // A slot may complete between a poll and a query. Check readiness first so that
        // this poll can reclaim its timing pages before the next submission. A busy
        // slot still needs collection, even for a fixed shot that normally defers it.
        template <typename CheckSlot, typename Maintain>
        [[nodiscard]] Preflight Prepare(app::FrameTime now, bool drawable, bool interrupted,
                                        CheckSlot checkSlot, Maintain maintain)
        {
            const bool frameDue = Plan(now, drawable, {}).frameDue;
            const bool pollDue = PollDue(now);
            if (!frameDue && !pollDue && !interrupted)
            {
                return Preflight::Idle;
            }
            const bool ready = frameDue && checkSlot();
            maintain(ready && !interrupted && CanDeferPoll(), pollDue);
            return ready ? Preflight::Ready : Preflight::Maintained;
        }

        void OnFrameStarted(app::FrameTime start)
        {
            m_Pacer.OnFrameStarted(start);
            m_Retry.reset();
        }

        void RetryFrame(app::FrameTime now) { m_Retry = now + kGpuPoll; }
        void RetryRebuild(app::FrameTime now) { m_Retry = now + kRebuildRetry; }
        [[nodiscard]] bool Retrying() const { return m_Retry.has_value(); }

        [[nodiscard]] bool PollDue(app::FrameTime now) const { return m_Poll && now >= *m_Poll; }

        void SchedulePoll(app::FrameTime now, bool needed)
        {
            if (!needed)
            {
                m_Poll.reset();
            }
            else if (!m_Poll || PollDue(now))
            {
                m_Poll = now + kGpuPoll;
            }
        }

        // Only consecutive successful fixed-shot submissions can defer scene collection.
        void OnSceneSubmitted() { ++m_Submissions; }
        void OnPoll() { m_Submissions = 0; }
        [[nodiscard]] bool CanDeferPoll() const
        {
            return !m_Retry && !m_Poll && m_Submissions && m_Submissions < m_PollInterval;
        }

    private:
        static constexpr auto kGpuPoll = std::chrono::milliseconds{2};
        static constexpr auto kRebuildRetry = std::chrono::milliseconds{5};
        app::FramePacer m_Pacer;
        std::optional<app::FrameTime> m_Retry;
        std::optional<app::FrameTime> m_Poll;
        uint32_t m_PollInterval;
        uint32_t m_Submissions = 0;
    };
}
