#include <origo/app/FramePacer.h>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace origo::app
{
    namespace
    {
        FrameTime::duration FramePeriod(FramePacerDesc desc)
        {
            if (desc.pacing == FramePacing::Uncapped)
            {
                return FrameTime::duration::zero();
            }
            constexpr FrameTime::duration kSecond = std::chrono::seconds{1};
            if (desc.pacing != FramePacing::FixedRate || desc.targetHz == 0 ||
                desc.targetHz > kSecond.count())
            {
                throw std::invalid_argument("Invalid frame pacing mode or rate");
            }
            // Round up without adding the divisor to a potentially large tick count.
            return FrameTime::duration{1 + (kSecond.count() - 1) / desc.targetHz};
        }
    }

    FramePacer::FramePacer(FramePacerDesc desc) : m_Desc(desc), m_Period(FramePeriod(desc))
    {
    }

    void FramePacer::Configure(FramePacerDesc desc, FrameTime now)
    {
        if (desc.pacing == m_Desc.pacing &&
            (desc.pacing == FramePacing::Uncapped || desc.targetHz == m_Desc.targetHz))
        {
            return;
        }
        m_Period = FramePeriod(desc);
        m_Desc = desc;
        Reset(now);
    }

    void FramePacer::Reset(FrameTime now) noexcept
    {
        m_NextStart = now;
    }

    FramePlan FramePacer::Plan(FrameTime now, const FrameDemand& demand) const noexcept
    {
        FramePlan plan{false, demand.maintenanceDeadline};
        if (demand.wantsFrame)
        {
            const auto render = std::max(m_NextStart, demand.retryNotBefore.value_or(now));
            plan.frameDue = render <= now;
            if (!plan.wakeDeadline || render < *plan.wakeDeadline)
            {
                plan.wakeDeadline = render;
            }
        }
        return plan;
    }

    void FramePacer::OnFrameStarted(FrameTime start)
    {
        if (start > FrameTime::max() - m_Period)
        {
            throw std::overflow_error("Frame deadline exceeds the clock range");
        }
        m_NextStart = start + m_Period;
    }

    std::optional<FrameTime::duration> EventWaitTimeout(FrameTime now,
                                                        std::optional<FrameTime> deadline) noexcept
    {
        if (!deadline)
        {
            return std::nullopt;
        }
        if (*deadline <= now)
        {
            return FrameTime::duration::zero();
        }

        // The positive distance between opposite clock extremes can exceed a signed duration.
        using Ticks = std::make_unsigned_t<FrameTime::rep>;
        const auto remaining = static_cast<Ticks>(deadline->time_since_epoch().count()) -
                               static_cast<Ticks>(now.time_since_epoch().count());
        // The window API reserves the largest value for an indefinite wait.
        constexpr FrameTime::duration kMaxWait =
            std::chrono::milliseconds{std::numeric_limits<uint32_t>::max() - 1};
        return FrameTime::duration{std::min<Ticks>(remaining, kMaxWait.count())};
    }

    std::optional<uint32_t> EventWaitTimeoutMs(FrameTime now,
                                               std::optional<FrameTime> deadline) noexcept
    {
        const auto timeout = EventWaitTimeout(now, deadline);
        if (!timeout)
        {
            return std::nullopt;
        }
        return static_cast<uint32_t>(
            std::chrono::ceil<std::chrono::milliseconds>(*timeout).count());
    }
}
