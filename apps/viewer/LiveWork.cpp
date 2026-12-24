#include "LiveWork.h"
#include "WindowCapture.h"

#include <nlohmann/json.hpp>

namespace origo::viewer
{
    using capture::Decision;

    nlohmann::json LiveWork::Slot::Describe(Phase state) const
    {
        static constexpr const char* names[] = {"empty",     "queued",   "waiting",  "recording",
                                                "submitted", "complete", "rejected", "cancelled",
                                                "expired",   "failed"};
        nlohmann::json row{{"key", std::to_string(key)},
                           {"id", std::to_string(id)},
                           {"timeoutMs", timeoutMs},
                           {"byteLimit", std::to_string(byteLimit)},
                           {"phase", names[static_cast<size_t>(state)]}};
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
        if (policy & 1)
        {
            return "restricted";
        }
        if (observe            ? args.size() != 3 || args[1] > kMaxTimeoutMs
            : verb == "cancel" ? args.size() != 2
                               : verb != "job" || args.size() != 1)
        {
            return "invalid";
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
            if (observe && (args[1] != slot.timeoutMs || args[2] != slot.byteLimit))
            {
                return "conflict";
            }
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
        if (!observe)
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
        free->byteLimit = args[2];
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

    void LiveWork::Slot::Update(capture::WorkObservation* work, bool locked, bool available,
                                uint64_t nowMs) noexcept
    {
        if (!reader)
        {
            if (locked)
            {
                return Finish(Phase::Rejected, Decision::Locked, nowMs);
            }
            if (nowMs >= deadlineMs)
            {
                return Finish(Phase::Expired, Decision::Expired, nowMs);
            }
            if (cancel.load())
            {
                return Finish(Phase::Cancelled, Decision::Cancelled, nowMs);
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

    void LiveWork::Advance(capture::WorkObservation* work, uint64_t policy, bool available,
                           uint64_t nowMs) noexcept
    {
        m_Waiting = false;
        m_Pending = 0;
        m_DeadlineMs = 0;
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
            slot.Update(work, (policy & 1) || slot.policy != policy, available, nowMs);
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
