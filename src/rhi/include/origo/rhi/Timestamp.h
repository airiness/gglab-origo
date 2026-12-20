#pragma once

#include <cstdint>
#include <optional>
#include <variant>

namespace origo::rhi
{
    class Queue;
    namespace detail
    {
        struct TimestampSlot;
    }

    enum class TimestampStage
    {
        AllCommands,
        EndOfPipe
    };

    enum class TimestampSupport
    {
        Supported,
        NoValidBits,
        InvalidClock
    };

    // One queue is one time domain. Only the conversion field for its stage is used.
    struct TimestampCapabilities
    {
        TimestampStage stage = TimestampStage::AllCommands;
        uint32_t validBits = 0;
        double nanosecondsPerTick = 0;
        uint64_t ticksPerSecond = 0;
        uint64_t domain = 0;
        uint32_t maxCount = 0;

        [[nodiscard]] TimestampSupport Support() const noexcept;
    };

    // A value token, not a reservation or a completion point.
    struct TimestampRecording
    {
        uint64_t domain;
        uint64_t page;
        uint64_t generation;
        uint32_t count;
        bool operator==(const TimestampRecording&) const = default;
    };

    struct TimestampSample
    {
        TimestampRecording recording;
        uint32_t index;
        uint64_t ticks;
    };

    enum class TimestampError
    {
        InvalidClock,
        MismatchedRecording,
        InvalidRange,
        AmbiguousWrap
    };

    struct TimestampDelta
    {
        uint64_t ticks;
        double nanoseconds;
    };

    // Bound the recording from before submission through observed completion using a host clock.
    [[nodiscard]] std::variant<TimestampDelta, TimestampError>
    MeasureTimestamps(const TimestampCapabilities& clock, TimestampSample first,
                      TimestampSample last, std::optional<uint64_t> upperBoundNs) noexcept;

    class TimestampPage
    {
    public:
        TimestampPage(TimestampPage&& other) noexcept;
        ~TimestampPage();
        [[nodiscard]] uint32_t Capacity() const noexcept;

    private:
        friend class Device;
        friend class Queue;
        friend class CommandList;
        TimestampPage(Queue& queue, detail::TimestampSlot& slot) noexcept;

        Queue* m_Queue;
        detail::TimestampSlot* m_Slot;
    };
}
