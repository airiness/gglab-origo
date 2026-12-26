#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace origo::app
{
    using FrameTime = std::chrono::steady_clock::time_point;

    enum class FramePacing
    {
        FixedRate,
        Uncapped
    };

    struct FramePacerDesc
    {
        FramePacing pacing = FramePacing::FixedRate;
        uint32_t targetHz = 60;
    };

    // The host retains demand and deadlines across early event wakes.
    struct FrameDemand
    {
        bool wantsFrame = false;
        std::optional<FrameTime> retryNotBefore;
        std::optional<FrameTime> maintenanceDeadline;
    };

    struct FramePlan
    {
        bool frameDue;
        // Empty when only an external event can make progress.
        std::optional<FrameTime> wakeDeadline;
    };

    class FramePacer
    {
    public:
        // A fixed rate must fit in one second of clock ticks. Uncapped ignores targetHz.
        explicit FramePacer(FramePacerDesc desc);
        // Invalid configurations throw std::invalid_argument and preserve the current plan.
        void Configure(FramePacerDesc desc, FrameTime now);
        void Reset(FrameTime now) noexcept;

        // A due frame permits preflight checks. Queries never consume that opportunity.
        [[nodiscard]] FramePlan Plan(FrameTime now, const FrameDemand& demand) const noexcept;
        // Call once after preflight, even if the operation later produces no output.
        // Throws std::overflow_error if the next start cannot be represented.
        void OnFrameStarted(FrameTime start);

    private:
        FramePacerDesc m_Desc;
        FrameTime::duration m_Period;
        FrameTime m_NextStart = FrameTime::min();
    };

    // Keep the clock precision until the platform selects its timer. Zero skips the call;
    // nullopt waits indefinitely. Long waits are split into finite chunks.
    [[nodiscard]] std::optional<FrameTime::duration>
    EventWaitTimeout(FrameTime now, std::optional<FrameTime> deadline) noexcept;
    // Round up for callers that accept only integer milliseconds.
    [[nodiscard]] std::optional<uint32_t>
    EventWaitTimeoutMs(FrameTime now, std::optional<FrameTime> deadline) noexcept;
}
