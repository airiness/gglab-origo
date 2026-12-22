#pragma once

#if ORIGO_VIEWER_PROFILING
#include <origo/app/FramePacer.h>
#include <origo/core/Require.h>
#include <origo/profiling/History.h>
#include <origo/rhi/Swapchain.h>

#include <utility>

namespace origo::viewer
{
    // A Start command and all subsequent members refer to the surface seen by the UI.
    struct MeasurementSurface
    {
        uint64_t generation = 0;

        [[nodiscard]] bool Changed(rhi::Extent2D client, const rhi::SwapchainInfo& info,
                                   bool rebuild) const
        {
            return rebuild || !client.width || !client.height || client != info.extent ||
                   (generation && generation != info.generation);
        }
    };

    // One monotonic nanosecond clock for both the start axis and its pre-operation spans.
    class WindowTiming
    {
    public:
        explicit WindowTiming(profiling::Clock clock = profiling::Clock::Steady()) : m_Clock(clock)
        {
            core::Require(clock.read && clock.ticksPerSecond == 1'000'000'000,
                          "Window timing requires a nanosecond clock");
        }

        void Enable(bool enabled) noexcept
        {
            if (m_Enabled && !enabled)
            {
                ++m_Reset;
                m_Previous.reset();
                m_Pending = {};
            }
            m_Enabled = enabled;
        }

        template <typename F> auto Poll(F poll)
        {
            const Span span(*this, m_Pending.poll);
            return poll();
        }

        [[nodiscard]] profiling::HostSpan* ProfileDelivery() noexcept
        {
            return m_Enabled ? &m_Pending.profileDelivery : nullptr;
        }

        template <typename F> void RetryPresentation(F settle)
        {
            const Span span(*this, m_Pending.presentRetry);
            settle();
        }

        template <typename F> bool FrameReady(F check)
        {
            const Span span(*this, m_Pending.frameCheck);
            const bool ready = check();
            if (m_Enabled && !ready)
            {
                ++m_Pending.frameNotReady;
            }
            return ready;
        }

        template <typename F> void WaitForEvents(F wait)
        {
            const Span span(*this, m_Pending.eventWait);
            wait();
        }

        [[nodiscard]] std::optional<profiling::HostTiming> Start(app::FrameTime start) noexcept
        {
            if (!m_Enabled)
            {
                return {};
            }
            m_Pending.startNs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(start.time_since_epoch())
                    .count());
            if (m_Previous)
            {
                m_Pending.intervalNs = m_Pending.startNs - *m_Previous;
            }
            m_Previous = m_Pending.startNs;
            return std::exchange(m_Pending, {});
        }

    private:
        uint64_t Now() const noexcept { return m_Clock.read(m_Clock.state); }

        struct Span
        {
            WindowTiming& timing;
            profiling::HostSpan& total;
            bool active = timing.m_Enabled;
            uint64_t reset = timing.m_Reset;
            uint64_t start = active ? timing.Now() : 0;
            ~Span()
            {
                if (active && reset == timing.m_Reset)
                {
                    total.nanoseconds += timing.Now() - start;
                    ++total.calls;
                }
            }
        };

        profiling::Clock m_Clock;
        bool m_Enabled = false;
        uint64_t m_Reset = 0;
        std::optional<uint64_t> m_Previous;
        profiling::HostTiming m_Pending;
    };
}
#endif
