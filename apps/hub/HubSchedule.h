#pragma once

#include <origo/app/FramePacer.h>

namespace origo::hub
{
    // Hub owns one output at a time. A pending presentation or a busy graphics point
    // needs maintenance even when drawing is paused. A deferred rebuild only limits drawing.
    class HubSchedule
    {
    public:
        void Reset(app::FrameTime now) { m_Pacer.Reset(now); }

        [[nodiscard]] app::FramePlan Plan(app::FrameTime now, bool minimized) const
        {
            return m_Pacer.Plan(now, {!minimized && !m_Poll, m_Retry, m_Poll});
        }

        // Normally check the previous output at preflight. On minimize, start draining it
        // immediately unless an earlier check has already established a retry time.
        [[nodiscard]] bool CheckOutputDue(app::FrameTime now, bool minimized) const
        {
            return m_Poll ? now >= *m_Poll : minimized || Plan(now, minimized).frameDue;
        }

        void PollLater(app::FrameTime now) { m_Poll = now + kRetryInterval; }
        void OutputReady() { m_Poll.reset(); }
        void RetryFrame(app::FrameTime now) { m_Retry = now + kRetryInterval; }

        void OnFrameStarted(app::FrameTime start)
        {
            m_Pacer.OnFrameStarted(start);
            m_Retry.reset();
        }

    private:
        static constexpr auto kRetryInterval = std::chrono::milliseconds{5};
        app::FramePacer m_Pacer{{}};
        std::optional<app::FrameTime> m_Poll;
        std::optional<app::FrameTime> m_Retry;
    };
}
