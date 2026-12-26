#include <origo/capture/WorkObservation.h>

#include <algorithm>

namespace origo::capture
{
    namespace
    {
        bool Active(const WorkJob& job) noexcept
        {
            return job.demand.reader &&
                   (job.state == JobState::Requested || job.state == JobState::Waiting ||
                    job.state == JobState::Ready);
        }

        bool Missing(const WorkJob& job) noexcept
        {
            return job.companion && *job.companion != Decision::Granted;
        }

        bool RequiresBoth(const WorkJob& job) noexcept
        {
            return job.demand.companion == Companion::Required && !job.demand.allowPartial;
        }
    }

    Decision WorkObservation::Check(const WorkDemand& request, WorkOffer offer,
                                    uint64_t now) const noexcept
    {
        if (!request.reader || !m_Target.run || !m_Target.operation ||
            request.target.run != m_Target.run || request.target.operation != m_Target.operation ||
            offer.target != m_Target)
        {
            return Decision::WrongTarget;
        }
        if (request.target != m_Target)
        {
            return Decision::Conflict;
        }
        if (request.deadline && now >= request.deadline)
        {
            return Decision::Expired;
        }
        if (!request.allowUpgrade)
        {
            return Decision::Locked;
        }
        if (offer.availability != Decision::Granted)
        {
            return offer.availability;
        }
        if (!offer.bytes)
        {
            return Decision::Unsupported;
        }
        if (offer.bytes > request.byteLimit || m_Target.capacity > m_Prefix.size())
        {
            return Decision::OverLimit;
        }
        return Decision::Granted;
    }

    Decision WorkObservation::Request(WorkDemand request) noexcept
    {
        if (m_State != BatchState::Open || !request.reader || Find(request.reader))
        {
            return Decision::Conflict;
        }
        for (auto& job : m_Jobs)
        {
            if (!job.demand.reader)
            {
                job = {request};
                return Decision::Granted;
            }
        }
        return Decision::Busy;
    }

    const WorkJob* WorkObservation::Find(uint64_t reader) const noexcept
    {
        for (const auto& job : m_Jobs)
        {
            if (reader && job.demand.reader == reader)
            {
                return &job;
            }
        }
        return nullptr;
    }

    bool WorkObservation::Cancel(uint64_t reader) noexcept
    {
        for (auto& job : m_Jobs)
        {
            if (Active(job) && job.demand.reader == reader)
            {
                job.state = JobState::Cancelled;
                return true;
            }
        }
        return false;
    }

    void WorkObservation::MarkUndelivered(WorkJob& job, Decision reason) const noexcept
    {
        if (m_WorkPending || job.state == JobState::Requested)
        {
            job.work = reason;
        }
        if (m_OtherPending && job.companion)
        {
            job.companion = reason;
        }
    }

    void WorkObservation::Expire(uint64_t now) noexcept
    {
        for (auto& job : m_Jobs)
        {
            if (Active(job) && job.demand.deadline && now >= job.demand.deadline)
            {
                MarkUndelivered(job, Decision::Expired);
                job.state = JobState::Expired;
            }
        }
    }

    bool WorkObservation::Seal(WorkOffer offer, uint64_t now, Decision companion) noexcept
    {
        if (m_State != BatchState::Open)
        {
            return false;
        }
        m_Bytes = offer.bytes;
        for (auto& job : m_Jobs)
        {
            if (!Active(job))
            {
                continue;
            }
            job.work = Check(job.demand, offer, now);
            if (job.work != Decision::Granted)
            {
                job.state = job.work == Decision::Expired ? JobState::Expired : JobState::Rejected;
                continue;
            }
            if (job.demand.companion != Companion::None)
            {
                job.companion = companion;
                if (Missing(job) && RequiresBoth(job))
                {
                    job.state = JobState::Rejected;
                    continue;
                }
                m_OtherPending |= !Missing(job);
            }
            job.state = JobState::Waiting;
            m_WorkPending = true;
        }
        m_State = m_WorkPending ? BatchState::Recording : BatchState::Released;
        return m_WorkPending;
    }

    bool WorkObservation::NeedsCompanion() const noexcept
    {
        return m_OtherPending;
    }

    bool WorkObservation::RequiresCompanionForWork() const noexcept
    {
        return m_State == BatchState::Recording && !m_Submits && m_OtherPending &&
               std::ranges::none_of(
                   m_Jobs, [](const WorkJob& job)
                   { return job.state == JobState::Waiting && !RequiresBoth(job); });
    }

    bool WorkObservation::RejectWork(Decision reason) noexcept
    {
        if (m_State != BatchState::Recording || m_Submits || reason == Decision::Granted)
        {
            return false;
        }
        for (auto& job : m_Jobs)
        {
            if (job.state == JobState::Waiting)
            {
                job.work = reason;
                if (job.companion == Decision::Granted)
                {
                    job.companion = Decision::Cancelled;
                }
                job.state = JobState::Rejected;
            }
        }
        m_WorkPending = m_OtherPending = false;
        m_State = BatchState::Released;
        return true;
    }

    bool WorkObservation::RejectCompanion(Decision reason) noexcept
    {
        if (m_State != BatchState::Recording || !m_OtherPending || m_Submits ||
            reason == Decision::Granted)
        {
            return false;
        }
        m_WorkPending = !RequiresCompanionForWork();
        m_OtherPending = false;
        for (auto& job : m_Jobs)
        {
            if (job.state == JobState::Waiting && job.companion)
            {
                job.companion = reason;
                if (RequiresBoth(job))
                {
                    job.state = JobState::Rejected;
                }
            }
        }
        if (!m_WorkPending)
        {
            m_State = BatchState::Released;
        }
        return true;
    }

    bool WorkObservation::Refused(uint64_t graph) noexcept
    {
        if (m_State != BatchState::Recording || !graph || (m_RetryGraph && m_RetryGraph != graph))
        {
            return false;
        }
        m_RetryGraph = graph;
        ++m_Submits;
        return true;
    }

    bool WorkObservation::Submitted(GraphId graph, LastUse last) noexcept
    {
        if (m_State != BatchState::Recording || graph.run != m_Target.run ||
            (m_RetryGraph && graph.graph != m_RetryGraph) ||
            graph.operation != m_Target.operation || !graph.graph || !graph.submission ||
            !graph.point)
        {
            return false;
        }
        ++m_Submits;
        m_Bound = graph;
        m_Last = last;
        m_Last.graphics = std::max(last.graphics, graph.point);
        m_State = BatchState::Submitted;
        return true;
    }

    void WorkObservation::Fail(Decision reason) noexcept
    {
        for (auto& job : m_Jobs)
        {
            if (Active(job) && job.state != JobState::Ready)
            {
                MarkUndelivered(job, reason);
                job.state = JobState::Failed;
            }
        }
    }

    void WorkObservation::Abort(bool pending) noexcept
    {
        if (m_State == BatchState::Recording)
        {
            Fail(Decision::Failed);
            m_State = BatchState::Cancelling;
            if (!pending)
            {
                Cancelled();
            }
        }
    }

    void WorkObservation::Cancelled() noexcept
    {
        if (m_State == BatchState::Cancelling)
        {
            m_WorkPending = m_OtherPending = false;
            m_State = BatchState::Released;
        }
    }

    void WorkObservation::Isolate() noexcept
    {
        if (m_State != BatchState::Released)
        {
            Fail(Decision::Unknown);
            m_State = BatchState::Isolated;
        }
    }

    void WorkObservation::Settle() noexcept
    {
        for (auto& job : m_Jobs)
        {
            if (job.state != JobState::Waiting || m_WorkPending)
            {
                continue;
            }
            // Record the individual result even if the reader must wait for its companion.
            if (!m_Counts)
            {
                job.work = Decision::Failed;
            }
            if (job.companion && m_OtherPending)
            {
                continue;
            }
            if (job.work != Decision::Granted || (Missing(job) && RequiresBoth(job)))
            {
                job.state = JobState::Failed;
            }
            else if (job.demand.publish)
            {
                job.state = JobState::Ready;
            }
            else
            {
                job.state = Missing(job) ? JobState::Partial : JobState::Complete;
            }
        }
    }

    bool WorkObservation::Work(GraphId graph, std::optional<WorkCounts> counts,
                               std::span<const WorkItem> prefix, uint64_t now) noexcept
    {
        if (m_State != BatchState::Submitted || m_Bound != graph || !m_WorkPending)
        {
            return false;
        }
        Expire(now);
        if (counts && counts->effective == std::min(counts->requested, m_Target.capacity) &&
            prefix.size() == counts->effective && prefix.size() <= m_Prefix.size())
        {
            m_Counts = counts;
            std::ranges::copy(prefix, m_Prefix.begin());
        }
        m_WorkPending = false;
        Settle();
        return true;
    }

    bool WorkObservation::Other(GraphId graph, bool success, uint64_t now) noexcept
    {
        if (m_State != BatchState::Submitted || m_Bound != graph || !m_OtherPending)
        {
            return false;
        }
        Expire(now);
        if (!success)
        {
            for (auto& job : m_Jobs)
            {
                if (job.state == JobState::Waiting && job.companion)
                {
                    job.companion = Decision::Failed;
                }
            }
        }
        m_OtherPending = false;
        Settle();
        return true;
    }

    bool WorkObservation::Publish(uint64_t reader, bool success) noexcept
    {
        for (auto& job : m_Jobs)
        {
            if (job.demand.reader == reader && job.state == JobState::Ready)
            {
                job.state = !success       ? JobState::Failed
                            : Missing(job) ? JobState::Partial
                                           : JobState::Complete;
                return true;
            }
        }
        return false;
    }

    bool WorkObservation::Retire(LastUse completed, bool borrowed) noexcept
    {
        if (m_State != BatchState::Submitted || m_WorkPending || m_OtherPending || borrowed ||
            completed.graphics < m_Last.graphics || completed.compute < m_Last.compute ||
            completed.copy < m_Last.copy)
        {
            return false;
        }
        m_State = BatchState::Released;
        return true;
    }

    std::optional<std::span<const WorkItem>> WorkObservation::Items(uint64_t reader) const noexcept
    {
        const auto* job = Find(reader);
        if (!job || !m_Counts ||
            (job->state != JobState::Complete && job->state != JobState::Partial &&
             job->state != JobState::Ready))
        {
            return {};
        }
        return std::span{m_Prefix}.first(m_Counts->effective);
    }
}
