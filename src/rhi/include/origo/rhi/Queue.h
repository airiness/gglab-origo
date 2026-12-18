#pragma once

#include <origo/rhi/CommandList.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <variant>

namespace origo::rhi
{
    namespace detail
    {
        struct RhiTestAccess;
    }

    // Swapchain.h defines these.
    class AcquiredImage;
    struct SubmittedImage;
    struct ImageNotEnqueued;

    class SyncPoint
    {
    public:
        [[nodiscard]] uint64_t GetValue() const { return m_Value; }

    private:
        friend class Queue;
        friend class Swapchain;
        SyncPoint(uint64_t queueId, uint64_t value) : m_QueueId(queueId), m_Value(value) {}

        uint64_t m_QueueId;
        uint64_t m_Value;
    };

    enum class CompletionStatus
    {
        Pending,
        Completed,
        Timeout
    };

    // The queue still holds the same reservation and the caller can retry or cancel.
    struct NotEnqueued
    {
        RhiError error;
        CommandList list;
    };

    // A borrowed queue whose address stays stable for the lifetime of its device.
    class Queue
    {
    public:
        ~Queue();

        [[nodiscard]] std::variant<TimestampCapabilities, RhiError> GetTimestampCapabilities();
        // Pending leaves the output and page untouched. A completed native read (including a
        // read error) consumes this generation. Supply exactly recording.count slots.
        [[nodiscard]] std::variant<CompletionStatus, RhiError>
        TryReadTimestamps(const TimestampPage& page, TimestampRecording recording, SyncPoint point,
                          std::span<uint64_t> ticks);

        [[nodiscard]] std::variant<CommandList, RhiError> Begin();
        // A usage or command-finalization error leaves the input list with the caller.
        [[nodiscard]] std::variant<SyncPoint, NotEnqueued, RhiError> Submit(CommandList&& list);
        // The batch must reference the acquired image and leave it in the Present layout.
        // Submission waits for the acquire. A definite not-enqueued result returns both the
        // list and the image with the same reservation; other errors leave them with the caller
        // only when nothing was submitted.
        [[nodiscard]] std::variant<SubmittedImage, ImageNotEnqueued, RhiError>
        Submit(CommandList&& list, AcquiredImage&& image);
        // Releases the reservation without GPU work. A point is returned only when retirement
        // targets the reserved value; resource uses recorded in the list never need one.
        [[nodiscard]] std::variant<std::optional<SyncPoint>, NotEnqueued, RhiError>
        Cancel(CommandList&& list);

        // Checks the submitted point's queue identity without polling completion.
        [[nodiscard]] bool Owns(SyncPoint point) const;
        [[nodiscard]] std::variant<CompletionStatus, RhiError> Query(SyncPoint point);
        [[nodiscard]] std::variant<CompletionStatus, RhiError> Wait(SyncPoint point,
                                                                    uint64_t timeoutNs);

    private:
        friend class Instance;
        friend class Device;
        friend class TimestampPage;
        friend class CommandList;
        friend class Swapchain;
        friend struct detail::RhiTestAccess;

        struct Impl;
        explicit Queue(std::unique_ptr<Impl> impl);
        [[nodiscard]] bool IsPending(const CommandList& list) const { return list.m_Queue == this; }
        [[nodiscard]] std::optional<RhiError> CheckSubmission(const CommandList& list) const;
        // The list no longer names a pending batch.
        static void Detach(CommandList& list) { list.m_Queue = nullptr; }
        [[nodiscard]] std::optional<RhiError> CheckPoint(SyncPoint point);
        void Abandon();

        std::unique_ptr<Impl> m_Impl;
    };
}
