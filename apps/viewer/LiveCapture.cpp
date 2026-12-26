#include "LiveCapture.h"

#include <charconv>
#include <nlohmann/json.hpp>

namespace origo::viewer
{
    namespace
    {
        bool ParseId(std::string_view text, uint64_t& value)
        {
            if (text.empty() || text.front() == '0')
            {
                return false;
            }
            const auto end = text.data() + text.size();
            const auto [next, error] = std::from_chars(text.data(), end, value);
            return error == std::errc{} && next == end;
        }

        bool ParseArguments(std::string_view command, std::span<uint64_t> args)
        {
            for (auto& arg : args)
            {
                const auto split = command.find(' ');
                if (split == command.npos)
                {
                    return false;
                }
                command.remove_prefix(split + 1);
                if (!ParseId(command.substr(0, command.find(' ')), arg))
                {
                    return false;
                }
            }
            return command.find(' ') == command.npos;
        }
    }

    LiveEvidence::LiveEvidence(std::string endpoint, uint64_t run, std::string_view backend,
                               uint64_t deviceGeneration, LiveWork* work)
        : m_Endpoint(std::move(endpoint)), m_Run(run), m_Backend(backend),
          m_DeviceGeneration(deviceGeneration), m_Work(work)
    {
    }

    void LiveEvidence::Publish(const capture::EvidenceIndex& history, bool restricted,
                               const SharedSelection& selection) noexcept
    {
        const auto policy = Policy();
        const bool locked = (policy & 1) != 0;
        const auto head = history.Head();
        if (restricted || head.run != m_Run)
        {
            if (!locked)
            {
                m_Policy.store(policy + 1);
            }
            return;
        }
        if (!locked && head.position == m_LastCutoff && selection == m_LastSelection)
        {
            return;
        }
        auto& snapshot = m_Snapshots[m_Write];
        const auto page = history.Browse({head}, snapshot.rows);
        if (page.status != capture::PageStatus::Ready || page.more)
        {
            if (!locked)
            {
                m_Policy.store(policy + 1);
            }
            return;
        }
        snapshot.cutoff = head.position;
        snapshot.evictedThrough = page.evictedThrough;
        snapshot.count = page.written;
        snapshot.selection = selection.primary.run == m_Run ? selection : SharedSelection{};
        m_LastSelection = selection;
        m_Write = m_Shared.exchange(m_Write | kFresh) & ~kFresh;
        m_LastCutoff = head.position;
        if (locked)
        {
            m_Policy.store(policy + 1);
        }
    }

    std::string LiveEvidence::Answer(std::string_view request, uint64_t policy)
    {
        using Json = nlohmann::json;
        const auto split = request.find(' ');
        if (split == request.npos || request.substr(0, split) != m_Endpoint)
        {
            return R"({"schema":"origo.viewer-live/1","status":"stale"})";
        }
        const auto command = request.substr(split + 1);
        const bool locked = (policy & 1) != 0;
        Json reply{{"schema", "origo.viewer-live/1"},
                   {"endpoint", m_Endpoint},
                   {"application", "viewer"},
                   {"backend", m_Backend},
                   {"configuration", ORIGO_VIEWER_BUILD_CONFIGURATION},
                   {"run", std::to_string(m_Run)},
                   {"deviceGeneration", std::to_string(m_DeviceGeneration)},
                   {"restricted", locked}};
        const auto result = [&](std::string_view status)
        {
            reply["status"] = status;
            return reply.dump();
        };
        if (policy != Policy())
        {
            return result("stale");
        }
        if (command == "status")
        {
            reply["operations"] = locked ? Json::array({"status"})
                                         : Json::array({"status", "latest", "show", "shared"});
            if (!locked && m_Work)
            {
                auto& operations = reply["operations"];
                if (m_Work->CanObserve())
                {
                    operations.push_back("observe");
                }
#if ORIGO_VIEWER_CAPTURE_IO
                if (m_Work->CanExport())
                {
                    operations.insert(operations.end(), {"freeze", "export"});
                    reply["snapshotSlots"] = LiveSnapshots::kVersions;
                    reply["exportAttempts"] = LiveSnapshots::kAttempts;
                }
#endif
                operations.insert(operations.end(), {"job", "cancel"});
                reply["maxTimeoutMs"] = LiveWork::kMaxTimeoutMs;
                reply["retentionMs"] = LiveWork::kRetentionMs;
                reply["jobSlots"] = LiveWork::kSlots;
            }
            return result("ok");
        }
        const auto verb = command.substr(0, command.find(' '));
        const size_t count = verb == "freeze"                        ? 4
                             : verb == "observe" || verb == "export" ? 3
                             : verb == "job"                         ? 1
                             : verb == "cancel" || verb == "show"    ? 2
                                                                     : 0;
        std::array<uint64_t, 4> values{};
        const auto args = std::span{values}.first(count);
        const bool latest = command == "latest";
        const bool shared = command == "shared";
        if (!latest && !shared && (!count || !ParseArguments(command, args)))
        {
            return result("invalid");
        }
        if (locked)
        {
            return result("restricted");
        }
        if (!latest && !shared && verb != "show")
        {
            return result(m_Work ? m_Work->Request(verb, args, policy, ObservationTime(), reply)
                                 : "denied");
        }
        const uint64_t operation = values[0], submission = values[1];
        if (m_Shared.load() & kFresh)
        {
            m_Read = m_Shared.exchange(m_Read) & ~kFresh;
        }
        const auto& snapshot = m_Snapshots[m_Read];
        reply["cutoff"] = std::to_string(snapshot.cutoff);
        reply["evictedThrough"] = std::to_string(snapshot.evictedThrough);
        if (shared)
        {
            const auto& selection = snapshot.selection;
            if (!selection.revision)
            {
                return result("not-found");
            }
            reply["selection"] = DescribeSelection(selection);
            reply["coverage"] =
                selection.primary.operation <= snapshot.evictedThrough ? "expired" : "live";
            return result("ok");
        }
        for (size_t i = snapshot.count; i > 0; --i)
        {
            const auto& row = snapshot.rows[i - 1].submission;
            const auto id = row.primary.id;
            if (!latest && id.operation != operation)
            {
                continue;
            }
            if (!row.publication || id.run != m_Run || (!latest && id.submission != submission))
            {
                return result("mismatch");
            }
            reply["evidence"] = DescribeSubmission(row);
            return result("ok");
        }
        // Sparse operations below the watermark have lost coverage, not proven existence.
        return result(!latest && operation <= snapshot.evictedThrough ? "expired" : "not-found");
    }
}
