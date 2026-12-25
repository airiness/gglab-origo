#pragma once

#include <origo/capture/Retention.h>
#include <origo/capture/WorkObservation.h>

#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <semaphore>
#include <thread>

namespace origo::viewer
{
    class WindowCapture;

    // Only the host touches the retained set. One independent reader crosses to the writer.
    class LiveSnapshots
    {
    public:
        // Leave room in the four-hold pool for the panel and an in-flight export.
        static constexpr size_t kVersions = 2;
        // Bound disk use even if all job keys are recycled. Failed attempts may leave staging data.
        static constexpr size_t kAttempts = 16;

        struct Reference
        {
            capture::GraphId graph{};
            uint64_t sequence = 0, cutoff = 0;
        };

        LiveSnapshots(uint32_t items, std::function<void()> wake);
        ~LiveSnapshots();
        [[nodiscard]] uint64_t Expire(uint64_t nowMs) noexcept;
        capture::Decision Freeze(WindowCapture& capture, uint64_t operation, uint64_t submission,
                                 uint64_t id, uint64_t expiresMs, Reference& result) noexcept;
        capture::Decision Start(uint64_t frozen, uint64_t job, uint64_t deadlineMs,
                                const std::atomic<bool>& cancel, Reference& result) noexcept;
        [[nodiscard]] capture::Decision Poll() noexcept;
        [[nodiscard]] bool Writing() const noexcept { return m_Writing; }
        void Revoke() noexcept;
        static std::string Directory(uint64_t run, uint64_t job);

    private:
        struct Version
        {
            uint64_t id = 0, expiresMs = 0;
            capture::SnapshotReader reader;
        };
        std::array<Version, kVersions> m_Versions{};
        size_t m_Attempts = 0;
        uint32_t m_Items;
        std::function<void()> m_Wake;
        const std::filesystem::path m_Root = std::filesystem::current_path();

        // One signal per write and one at shutdown. Poll consumes a completed transfer
        // before the host can reuse the mailbox or the job's cancellation flag.
        bool m_Writing = false;
        uint64_t m_Job = 0, m_DeadlineMs = 0;
        const std::atomic<bool>* m_Cancel = nullptr;
        capture::SnapshotReader m_Reader;
        std::counting_semaphore<2> m_Start{0};
        std::atomic<capture::Decision> m_Result{capture::Decision::Unknown};
        std::atomic<bool> m_Revoked{false}, m_Stop{false};
        std::thread m_Worker;

        void Serve() noexcept;
        capture::Decision Write() const;
    };
}
