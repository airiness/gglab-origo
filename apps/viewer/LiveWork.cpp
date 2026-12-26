#include "LiveWork.h"
#include "WindowCapture.h"

#include <nlohmann/json.hpp>

namespace origo::viewer
{
    using capture::Decision;

    LiveWork::LiveWork(std::function<void()> wake, bool observe,
                       [[maybe_unused]] uint32_t exportItems)
        : m_Wake(std::move(wake)), m_Observe(observe)
    {
#if ORIGO_VIEWER_CAPTURE_IO
        if (exportItems)
        {
            m_Snapshots = std::make_unique<LiveSnapshots>(exportItems, m_Wake);
        }
#endif
    }

    bool LiveWork::CanExport() const noexcept
    {
#if ORIGO_VIEWER_CAPTURE_IO
        return bool(m_Snapshots);
#else
        return false;
#endif
    }

    bool LiveWork::Writing() const noexcept
    {
#if ORIGO_VIEWER_CAPTURE_IO
        return m_Snapshots && m_Snapshots->Writing();
#else
        return false;
#endif
    }

    void LiveWork::Revoke() noexcept
    {
#if ORIGO_VIEWER_CAPTURE_IO
        if (m_Snapshots)
        {
            m_Snapshots->Revoke();
        }
#endif
    }

    nlohmann::json LiveWork::Slot::Describe(Phase state) const
    {
        static constexpr const char* names[] = {"empty",     "queued",  "waiting",  "recording",
                                                "submitted", "writing", "complete", "rejected",
                                                "cancelled", "expired", "failed"};
        nlohmann::json row{{"key", std::to_string(key)},
                           {"id", std::to_string(id)},
                           {"timeoutMs", timeoutMs},
                           {"phase", names[static_cast<size_t>(state)]}};
        if (kind == Kind::Observe)
        {
            row["byteLimit"] = std::to_string(byteLimit);
        }
#if ORIGO_VIEWER_CAPTURE_IO
        else
        {
            row["kind"] = kind == Kind::Freeze ? "freeze" : "export";
            row["freezeId"] = std::to_string(frozen);
            if (kind == Kind::Freeze)
            {
                row["targetOperation"] = std::to_string(targetOperation);
                row["targetSubmission"] = std::to_string(targetSubmission);
            }
            if (state >= Phase::Writing && snapshot.cutoff)
            {
                row["operation"] = std::to_string(snapshot.graph.operation);
                row["submission"] = std::to_string(snapshot.graph.submission);
                row["point"] = std::to_string(snapshot.graph.point);
                row["sequence"] = std::to_string(snapshot.sequence);
                row["cutoff"] = std::to_string(snapshot.cutoff);
                if (kind == Kind::Export && state == Phase::Complete)
                {
                    row["directory"] = LiveSnapshots::Directory(snapshot.graph.run, id);
                }
            }
        }
#endif
        if (state >= Phase::Recording && operation)
        {
            row["operation"] = std::to_string(operation);
        }
        if (state >= Phase::Submitted && graph)
        {
            row["submission"] = std::to_string(graph->submission);
            row["point"] = std::to_string(graph->point);
        }
        if (state >= Phase::Complete)
        {
            row["decision"] = DecisionName(decision);
            if (bytes)
            {
                row["requiredBytes"] = std::to_string(bytes);
            }
            if (counts)
            {
                row["requested"] = counts->requested;
                row["effective"] = counts->effective;
            }
        }
        return row;
    }

    std::string_view LiveWork::Request(std::string_view verb, std::span<const uint64_t> args,
                                       uint64_t policy, uint64_t nowMs, nlohmann::json& reply)
    {
        const bool observe = verb == "observe";
        const bool freeze = verb == "freeze";
        const bool save = verb == "export";
        const bool create = observe || freeze || save;
        const auto kind = freeze ? Kind::Freeze : save ? Kind::Export : Kind::Observe;
        if (policy & 1)
        {
            return "restricted";
        }
        if (create             ? args.size() != (freeze ? 4u : 3u) || args[1] > kMaxTimeoutMs
            : verb == "cancel" ? args.size() != 2
                               : verb != "job" || args.size() != 1)
        {
            return "invalid";
        }
        if ((observe && !CanObserve()) || ((freeze || save) && !CanExport()))
        {
            return "denied";
        }
        Slot* free = nullptr;
        for (auto& slot : m_Slots)
        {
            const auto state = slot.phase.load();
            if (state == Phase::Empty ||
                (state >= Phase::Complete && nowMs >= slot.finishedMs + kRetentionMs))
            {
                if (!free)
                {
                    free = &slot;
                }
                continue;
            }
            if (slot.key != args[0])
            {
                continue;
            }
            if (create && (kind != slot.kind || args[1] != slot.timeoutMs ||
                           (observe && args[2] != slot.byteLimit)))
            {
                return "conflict";
            }
#if ORIGO_VIEWER_CAPTURE_IO
            if ((freeze && (args[2] != slot.targetOperation || args[3] != slot.targetSubmission)) ||
                (save && args[2] != slot.frozen))
            {
                return "conflict";
            }
#endif
            if (verb == "cancel")
            {
                if (args[1] != slot.id)
                {
                    return "mismatch";
                }
                if (state < Phase::Complete && !slot.cancel.exchange(true))
                {
                    m_Wake();
                }
            }
            reply["job"] = slot.Describe(state);
            return "ok";
        }
        if (!create)
        {
            return "not-found";
        }
        if (!free || !m_NextId)
        {
            return "busy";
        }

        free->key = args[0];
        free->id = m_NextId++;
        free->policy = policy;
        free->timeoutMs = args[1];
        free->deadlineMs = nowMs + args[1];
        free->kind = kind;
        free->byteLimit = observe ? args[2] : 0;
#if ORIGO_VIEWER_CAPTURE_IO
        free->targetOperation = freeze ? args[2] : 0;
        free->targetSubmission = freeze ? args[3] : 0;
        free->frozen = save ? args[2] : free->id;
        free->snapshot = {};
#endif
        free->operation = free->reader = free->bytes = 0;
        free->graph.reset();
        free->counts.reset();
        free->cancel.store(false);
        free->phase.store(Phase::Queued);
        m_Wake();
        reply["job"] = free->Describe(Phase::Queued);
        return "ok";
    }

    void LiveWork::Slot::Finish(Phase result, Decision reason, uint64_t nowMs) noexcept
    {
        finishedMs = nowMs;
        decision = reason;
        // The worker can recycle this slot after publication. Never touch its
        // non-atomic fields again without first seeing another active phase.
        phase.store(result);
    }

    bool LiveWork::Slot::Ready(bool locked, uint64_t nowMs) noexcept
    {
        if (locked)
        {
            Finish(Phase::Rejected, Decision::Locked, nowMs);
        }
        else if (nowMs >= deadlineMs)
        {
            Finish(Phase::Expired, Decision::Expired, nowMs);
        }
        else if (cancel.load())
        {
            Finish(Phase::Cancelled, Decision::Cancelled, nowMs);
        }
        else
        {
            return true;
        }
        return false;
    }

    void LiveWork::Slot::Update(capture::WorkObservation* work, bool locked, bool available,
                                uint64_t nowMs) noexcept
    {
        if (!reader)
        {
            if (!Ready(locked, nowMs))
            {
                return;
            }
            if (!available)
            {
                return Finish(Phase::Rejected, Decision::Busy, nowMs);
            }
            phase.store(Phase::Waiting);
            return;
        }

        const auto* job =
            work && work->Target().operation == operation ? work->Find(reader) : nullptr;
        if (!job)
        {
            return Finish(Phase::Failed, Decision::Failed, nowMs);
        }
        if (locked || cancel.load())
        {
            (void)work->Cancel(reader);
        }
        if (!graph && work->Bound() && job->state != capture::JobState::Rejected)
        {
            graph = work->Bound();
            phase.store(Phase::Submitted);
        }
        bytes = work->Bytes();
        using enum capture::JobState;
        switch (job->state)
        {
        case Requested:
        case Waiting:
            return;
        case Complete:
            counts = work->Counts();
            return Finish(Phase::Complete, Decision::Granted, nowMs);
        case Rejected:
            return Finish(Phase::Rejected, job->work, nowMs);
        case Cancelled:
            return Finish(Phase::Cancelled, Decision::Cancelled, nowMs);
        case Expired:
            return Finish(Phase::Expired, Decision::Expired, nowMs);
        default:
            return Finish(Phase::Failed,
                          job->work == Decision::Unknown ? Decision::Unknown : Decision::Failed,
                          nowMs);
        }
    }

#if ORIGO_VIEWER_CAPTURE_IO
    void LiveWork::Slot::UpdateSnapshot(LiveSnapshots& snapshots, WindowCapture& capture,
                                        bool locked, uint64_t nowMs) noexcept
    {
        if (phase.load() == Phase::Writing)
        {
            const auto result = snapshots.Poll();
            if (result == Decision::Unknown)
            {
                return;
            }
            const auto terminal = result == Decision::Granted     ? Phase::Complete
                                  : result == Decision::Cancelled ? Phase::Cancelled
                                  : result == Decision::Expired   ? Phase::Expired
                                                                  : Phase::Failed;
            return Finish(terminal, result, nowMs);
        }
        if (!Ready(locked, nowMs))
        {
            return;
        }
        const auto result = kind == Kind::Freeze
                                ? snapshots.Freeze(capture, targetOperation, targetSubmission, id,
                                                   nowMs + kRetentionMs, snapshot)
                                : snapshots.Start(frozen, id, deadlineMs, cancel, snapshot);
        if (result != Decision::Granted)
        {
            return Finish(result == Decision::Expired ? Phase::Expired : Phase::Rejected, result,
                          nowMs);
        }
        if (kind == Kind::Freeze)
        {
            return Finish(Phase::Complete, result, nowMs);
        }
        phase.store(Phase::Writing);
    }
#endif

    void LiveWork::Advance(capture::WorkObservation* work, uint64_t policy, bool available,
                           uint64_t nowMs, [[maybe_unused]] WindowCapture* capture) noexcept
    {
        m_Waiting = false;
        m_Pending = 0;
        m_DeadlineMs = 0;
#if ORIGO_VIEWER_CAPTURE_IO
        if (m_Snapshots)
        {
            m_DeadlineMs = m_Snapshots->Expire(nowMs);
        }
#endif
        if (work && work->State() == capture::BatchState::Submitted)
        {
            work->Expire(nowMs);
        }
        for (auto& slot : m_Slots)
        {
            const auto state = slot.phase.load();
            if (state == Phase::Empty || state >= Phase::Complete)
            {
                continue;
            }
            const bool locked = (policy & 1) || slot.policy != policy;
#if ORIGO_VIEWER_CAPTURE_IO
            if (slot.kind != Kind::Observe)
            {
                if (capture)
                {
                    slot.UpdateSnapshot(*m_Snapshots, *capture, locked, nowMs);
                }
                else
                {
                    slot.Finish(Phase::Rejected, Decision::Unsupported, nowMs);
                }
                const auto next = slot.phase.load();
                m_Pending += next == Phase::Writing;
                if (next == Phase::Complete &&
                    (!m_DeadlineMs || nowMs + kRetentionMs < m_DeadlineMs))
                {
                    // A new frozen reader must expire even if drawing stays paused.
                    m_DeadlineMs = nowMs + kRetentionMs;
                }
                continue;
            }
#endif
            slot.Update(work, locked, available, nowMs);
            const auto next = slot.phase.load();
            if (next >= Phase::Complete || next == Phase::Queued)
            {
                continue;
            }
            ++m_Pending;
            m_Waiting |= next == Phase::Waiting;
            if (!m_DeadlineMs || slot.deadlineMs < m_DeadlineMs)
            {
                m_DeadlineMs = slot.deadlineMs;
            }
        }
    }

    void LiveWork::Attach(capture::WorkObservation& work, uint64_t nowMs) noexcept
    {
        uint64_t reader = 1;
        for (auto& slot : m_Slots)
        {
            if (slot.phase.load() != Phase::Waiting)
            {
                continue;
            }
            slot.Update(nullptr, false, true, nowMs);
            if (slot.phase.load() != Phase::Waiting)
            {
                continue;
            }
            const auto result =
                work.Request({work.Target(), reader, slot.byteLimit, slot.deadlineMs});
            if (result != Decision::Granted)
            {
                slot.Finish(Phase::Rejected, result, nowMs);
                continue;
            }
            slot.reader = reader++;
            slot.operation = work.Target().operation;
            slot.phase.store(Phase::Recording);
        }
        m_Waiting = false;
    }
}
