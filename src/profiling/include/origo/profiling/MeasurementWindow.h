#pragma once

#include <origo/profiling/History.h>

namespace origo::profiling
{
    // Default sampling window. A host can admit a different size after checking retention.
    inline constexpr int kDefaultMeasurementMembers = 300;

    enum class Anchor
    {
        Operation,
        Scene,
        Output,
        Independent
    };
    enum class WindowState
    {
        Warmup,
        Recording,
        Collecting,
        Review
    };
    enum class StopReason
    {
        Complete,
        Deadline,
        Stopped,
        AttemptLimit,
        ConfigurationChanged
    };

    struct WindowPlan
    {
        size_t members;
        size_t warmup;
        size_t maxAttempts;
        uint64_t deadline;
        Anchor anchor = Anchor::Scene;
        bool requireSceneTime = true;
        bool requireOutputTime = false;
        bool requireWork = false;
    };

    struct Coverage
    {
        size_t members = 0;
        size_t scene = 0;
        size_t output = 0;
        size_t work = 0;
        size_t joint = 0;
        size_t nonzeroWork = 0;
        size_t missingRequired = 0;
        size_t excluded = 0;
        size_t expired = 0;
        bool complete = false;
        bool businessValid = true;
    };

    [[nodiscard]] Coverage Summarize(const Snapshot& snapshot, const WindowPlan& plan);

    struct MeasurementProgress
    {
        size_t pending = 0;
        size_t failed = 0;
    };

    // Holds the original execution set through collection. Sealing copies it once.
    class MeasurementWindow
    {
    public:
        MeasurementWindow(History& history, WindowPlan plan);
        ~MeasurementWindow();
        MeasurementWindow(const MeasurementWindow&) = delete;
        MeasurementWindow& operator=(const MeasurementWindow&) = delete;
        void Observe(Handle handle);
        // The host supplies a monotonic deadline clock, independent of GPU ticks.
        // At or after the deadline, seal as Deadline even if all members are ready.
        // Hosts check before polling late deliveries and after observing progress.
        bool Collect(uint64_t now);
        void Stop();
        // A host condition can change without another recorded operation (e.g. minimize).
        void ConfigurationChanged();
        [[nodiscard]] MeasurementProgress Progress() const noexcept;
        [[nodiscard]] WindowState State() const noexcept { return m_State; }
        [[nodiscard]] StopReason Reason() const noexcept { return m_Reason; }
        [[nodiscard]] size_t Warmed() const noexcept { return m_Warmed; }
        [[nodiscard]] size_t Attempts() const noexcept { return m_Attempts; }
        [[nodiscard]] size_t Failures() const noexcept { return m_Failures; }
        [[nodiscard]] uint64_t FailedTicks() const noexcept { return m_FailedTicks; }
        [[nodiscard]] size_t Size() const noexcept
        {
            return m_Report.data ? m_Report.data->members.size() : m_Members.size();
        }
        [[nodiscard]] const Frozen& Report() const noexcept { return m_Report; }
        [[nodiscard]] const WindowPlan& Plan() const noexcept { return m_Plan; }

    private:
        void Seal(StopReason reason);
        void Release() noexcept;
        History& m_History;
        WindowPlan m_Plan;
        WindowState m_State;
        StopReason m_Reason = StopReason::Complete;
        size_t m_Warmed = 0, m_Attempts = 0, m_Failures = 0;
        uint64_t m_FailedTicks = 0, m_Configuration = 0, m_LastOperation = 0;
        std::vector<Handle> m_Members;
        size_t m_Collected = 0;
        Frozen m_Report;
        std::shared_ptr<Snapshot> m_Reserved;
    };
}
