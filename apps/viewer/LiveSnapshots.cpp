#include "LiveSnapshots.h"
#include "WindowCapture.h"

#include <origo/capture/Package.h>

#include <algorithm>
#include <format>

namespace origo::viewer
{
    using capture::Decision;

    namespace
    {
        LiveSnapshots::Reference Identify(const capture::ExecutionSnapshot& snapshot)
        {
            const auto& row = snapshot.row.submission;
            return {row.primary.id, row.publication->sequence, snapshot.cutoff};
        }
    }

    LiveSnapshots::LiveSnapshots(uint32_t items, std::function<void()> wake)
        : m_Items(items), m_Wake(std::move(wake)), m_Worker([this] { Serve(); })
    {
    }

    LiveSnapshots::~LiveSnapshots()
    {
        Revoke();
        m_Stop.store(true);
        m_Start.release();
        m_Worker.join();
    }

    void LiveSnapshots::Revoke() noexcept
    {
        // Either the pipe or the host can withdraw access. Only the host expires readers.
        m_Revoked.store(true);
    }

    uint64_t LiveSnapshots::Expire(uint64_t nowMs) noexcept
    {
        uint64_t next = 0;
        for (auto& version : m_Versions)
        {
            if (version.reader && (m_Revoked.load() || nowMs >= version.expiresMs))
            {
                version = {};
            }
            if (version.reader && (!next || next > version.expiresMs))
            {
                next = version.expiresMs;
            }
        }
        return next;
    }

    Decision LiveSnapshots::Freeze(WindowCapture& capture, uint64_t operation, uint64_t submission,
                                   uint64_t id, uint64_t expiresMs, Reference& result) noexcept
    {
        if (m_Revoked.load())
        {
            return Decision::Locked;
        }
        const auto& history = capture.History();
        std::array<capture::IndexedEvidence, 1> rows{};
        const auto page = history.Browse({history.Head({operation, operation})}, rows);
        const auto& row = rows.front().submission;
        if (!page.written && operation <= page.evictedThrough)
        {
            return Decision::Expired;
        }
        if (page.written != 1 || page.more || !row.publication ||
            row.primary.id.submission != submission)
        {
            return Decision::WrongTarget;
        }
        for (auto& version : m_Versions)
        {
            if (version.reader)
            {
                continue;
            }
            const auto hold = capture.Hold(row.primary.id, {0, m_Items});
            if (!hold)
            {
                return hold.failure == capture::RetentionFailure::TooLarge ? Decision::OverLimit
                                                                           : Decision::Busy;
            }
            auto reader = capture.Freeze(hold.key);
            (void)capture.Release(hold.key);
            if (!reader)
            {
                return Decision::Busy;
            }
            result = Identify(*reader);
            version = {id, expiresMs, std::move(reader)};
            return Decision::Granted;
        }
        return Decision::Busy;
    }

    Decision LiveSnapshots::Start(uint64_t frozen, uint64_t job, uint64_t deadlineMs,
                                  const std::atomic<bool>& cancel, Reference& result) noexcept
    {
        if (m_Revoked.load())
        {
            return Decision::Locked;
        }
        const auto it = std::ranges::find(m_Versions, frozen, &Version::id);
        if (it == m_Versions.end())
        {
            return Decision::Expired;
        }
        if (m_Attempts == kAttempts)
        {
            return Decision::OverLimit;
        }
        if (m_Writing)
        {
            return Decision::Busy;
        }
        m_Reader = it->reader.Share();
        if (!m_Reader)
        {
            return Decision::Busy;
        }
        result = Identify(*m_Reader);
        ++m_Attempts;
        m_Writing = true;
        m_Job = job;
        m_DeadlineMs = deadlineMs;
        m_Cancel = &cancel;
        m_Result.store(Decision::Unknown);
        m_Start.release();
        return Decision::Granted;
    }

    Decision LiveSnapshots::Poll() noexcept
    {
        const auto result = m_Result.load();
        if (result != Decision::Unknown)
        {
            m_Writing = false;
        }
        return result;
    }

    std::string LiveSnapshots::Directory(uint64_t run, uint64_t job)
    {
        return std::format("origo-live-{}-{}", run, job);
    }

    Decision LiveSnapshots::Write() const
    {
        const auto check = [&]
        {
            if (m_Revoked.load() || m_Cancel->load())
            {
                return Decision::Cancelled;
            }
            return ObservationTime() >= m_DeadlineMs ? Decision::Expired : Decision::Granted;
        };
        if (const auto reason = check(); reason != Decision::Granted)
        {
            return reason;
        }
        const auto path = m_Root / Directory(m_Reader->row.submission.primary.id.run, m_Job);
        auto package = capture::StagedPackage::StageSnapshot(*m_Reader, path);
        // Publication is the commit boundary. Once admitted, report its actual outcome
        // even if cancellation or shutdown races the final manifest operation.
        if (const auto reason = check(); reason != Decision::Granted)
        {
            return reason;
        }
        package.Publish();
        return Decision::Granted;
    }

    void LiveSnapshots::Serve() noexcept
    {
        for (;;)
        {
            m_Start.acquire();
            if (m_Stop.load())
            {
                return;
            }
            auto result = Decision::Failed;
            try
            {
                result = Write();
            }
            catch (...)
            {
                // A failed stage or publication never authorizes a retry in the same directory.
            }
            m_Reader = {};
            m_Result.store(result);
            try
            {
                m_Wake();
            }
            catch (...)
            {
                // The result remains available at the next host boundary.
            }
        }
    }
}
