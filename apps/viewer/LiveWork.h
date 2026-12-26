#pragma once

#if ORIGO_VIEWER_CAPTURE_IO
#include "LiveSnapshots.h"
#endif
#include <origo/capture/WorkObservation.h>
#include <nlohmann/json_fwd.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <string_view>
#include <utility>

namespace origo::viewer
{
    class WindowCapture;

    // One pipe worker owns admission and key reuse. Only the host can attach a
    // reader to an attempt or settle it. Neither thread waits for the other.
    class LiveWork
    {
    public:
        static constexpr uint64_t kMaxTimeoutMs = 60000;
        static constexpr uint64_t kRetentionMs = 30000;
        static constexpr size_t kSlots = 16;

        explicit LiveWork(std::function<void()> wake, bool observe = true,
                          uint32_t exportItems = 0);
        [[nodiscard]] bool CanObserve() const noexcept { return m_Observe; }
        [[nodiscard]] bool CanExport() const noexcept;
        [[nodiscard]] bool Writing() const noexcept;
        void Revoke() noexcept;

        // Transport thread. A missing job after the retention period is ambiguous.
        std::string_view Request(std::string_view verb, std::span<const uint64_t> args,
                                 uint64_t policy, uint64_t nowMs, nlohmann::json& reply);

        // Host thread. The deadline also applies when there is no drawable surface.
        void Advance(capture::WorkObservation* work, uint64_t policy, bool available,
                     uint64_t nowMs, WindowCapture* capture = nullptr) noexcept;
        void Attach(capture::WorkObservation& work, uint64_t nowMs) noexcept;
        [[nodiscard]] bool Waiting() const noexcept { return m_Waiting; }
        [[nodiscard]] uint64_t DeadlineMs() const noexcept { return m_DeadlineMs; }
        [[nodiscard]] size_t Pending() const noexcept { return m_Pending; }

    private:
        enum class Phase
        {
            Empty,
            Queued,
            Waiting,
            Recording,
            Submitted,
            Writing,
            Complete,
            Rejected,
            Cancelled,
            Expired,
            Failed
        };

        enum class Kind
        {
            Observe,
            Freeze,
            Export
        };

        struct Slot
        {
            std::atomic<Phase> phase{Phase::Empty};
            std::atomic<bool> cancel{false};
            // Immutable from Queued through the retention period.
            Kind kind = Kind::Observe;
            uint64_t key = 0, id = 0, policy = 0, timeoutMs = 0, deadlineMs = 0, byteLimit = 0;
#if ORIGO_VIEWER_CAPTURE_IO
            uint64_t targetOperation = 0, targetSubmission = 0, frozen = 0;
            LiveSnapshots::Reference snapshot{};
            void UpdateSnapshot(LiveSnapshots& snapshots, WindowCapture& capture, bool locked,
                                uint64_t nowMs) noexcept;
#endif
            // Published once at Recording, Submitted and terminal respectively.
            uint64_t reader = 0, operation = 0;
            std::optional<capture::GraphId> graph;
            uint64_t finishedMs = 0, bytes = 0;
            capture::Decision decision{};
            std::optional<capture::WorkCounts> counts;

            void Finish(Phase result, capture::Decision reason, uint64_t nowMs) noexcept;
            [[nodiscard]] bool Ready(bool locked, uint64_t nowMs) noexcept;
            void Update(capture::WorkObservation* work, bool locked, bool available,
                        uint64_t nowMs) noexcept;
            [[nodiscard]] nlohmann::json Describe(Phase state) const;
        };
        std::function<void()> m_Wake;
        const bool m_Observe;
        std::array<Slot, kSlots> m_Slots{};
        uint64_t m_NextId = 1;
        uint64_t m_DeadlineMs = 0;
        size_t m_Pending = 0;
        bool m_Waiting = false;
#if ORIGO_VIEWER_CAPTURE_IO
        // Join the writer before the job slots and their cancellation flags go away.
        std::unique_ptr<LiveSnapshots> m_Snapshots;
#endif
    };
}
