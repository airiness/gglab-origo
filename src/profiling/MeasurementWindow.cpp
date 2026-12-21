#include <origo/profiling/MeasurementWindow.h>

#include <stdexcept>

namespace origo::profiling
{
    Coverage Summarize(const Snapshot& snapshot, const WindowPlan& plan)
    {
        Coverage result;
        result.members = snapshot.members.size();
        for (const auto& sample : snapshot.members)
        {
            const auto scene = sample.sceneGraph.state == Availability::Available;
            const auto output = sample.outputGraph.state == Availability::Available;
            const auto work = sample.work.state == Availability::Available;
            result.expired += sample.Pending();
            result.missingRequired += (plan.requireSceneTime && !scene) ||
                                      (plan.requireOutputTime && !output) ||
                                      (plan.requireWork && !work);
            if (!sample.Eligible())
            {
                result.businessValid = false;
                ++result.excluded;
                continue;
            }
            result.scene += scene;
            result.output += output;
            result.work += work;
            result.joint += scene && work;
            result.nonzeroWork += scene && work && sample.work.effective != 0;
        }
        result.complete = result.members == plan.members && !result.missingRequired;
        return result;
    }

    MeasurementWindow::MeasurementWindow(History& history, WindowPlan plan)
        : m_History(history), m_Plan(plan),
          m_State(plan.warmup ? WindowState::Warmup : WindowState::Recording)
    {
        if (!plan.members || plan.maxAttempts < plan.members ||
            plan.warmup > plan.maxAttempts - plan.members || !plan.deadline ||
            plan.members > history.PinsAvailable() || !history.CanFreeze(plan.members))
        {
            throw std::invalid_argument(
                "Invalid measurement range or insufficient retention budget");
        }
        m_Members.reserve(plan.members);
        // Pin capacity and CPU copy storage must both survive unrelated reader activity.
        // No allocation or retry may move the cutoff once the deadline is observed.
        m_Reserved = m_History.ReserveSnapshot(plan.members, m_Report);
        if (!m_Reserved)
        {
            throw std::bad_alloc{};
        }
        m_History.m_Pins += plan.members;
    }

    MeasurementWindow::~MeasurementWindow()
    {
        if (m_Reserved)
        {
            Release();
        }
    }

    void MeasurementWindow::Release() noexcept
    {
        m_History.m_Pins -= m_Plan.members - m_Members.size();
        for (auto handle : m_Members)
        {
            m_History.Release(handle);
        }
        m_Members.clear();
    }

    void MeasurementWindow::Observe(Handle handle)
    {
        if (m_State == WindowState::Collecting || m_State == WindowState::Review)
        {
            return;
        }
        const auto* sample = m_History.Find(handle);
        if (!sample || !sample->configuration || sample->key.operation <= m_LastOperation)
        {
            throw std::invalid_argument("Stale measurement member");
        }
        if (m_Configuration && sample->configuration != m_Configuration)
        {
            Seal(StopReason::ConfigurationChanged);
            return;
        }
        m_LastOperation = sample->key.operation;
        m_Configuration = sample->configuration;
        ++m_Attempts;
        const bool member =
            m_Plan.anchor == Anchor::Operation ||
            (m_Plan.anchor == Anchor::Scene && sample->sequence && sample->sceneGraph.id.point) ||
            (m_Plan.anchor == Anchor::Output && sample->outputGraph.id.point) ||
            (m_Plan.anchor == Anchor::Independent && !sample->scene && sample->sceneGraph.id.point);
        if (!member)
        {
            ++m_Failures;
            for (size_t i = 0; i < sample->scopeCount; ++i)
            {
                const auto& scope = sample->scopes[i];
                if (scope.parent == kNoScope)
                {
                    const auto ticks = scope.ElapsedTicks().value_or(0);
                    m_FailedTicks =
                        ticks > UINT64_MAX - m_FailedTicks ? UINT64_MAX : m_FailedTicks + ticks;
                }
            }
        }
        else if (m_State == WindowState::Warmup)
        {
            if (++m_Warmed == m_Plan.warmup)
            {
                m_State = WindowState::Recording;
            }
        }
        else
        {
            ++m_History.m_Slots[handle.slot].pins;
            m_Members.push_back(handle);
            if (m_Members.size() == m_Plan.members)
            {
                m_State = WindowState::Collecting;
                return;
            }
        }
        if (m_Attempts == m_Plan.maxAttempts)
        {
            Seal(StopReason::AttemptLimit);
        }
    }

    void MeasurementWindow::Seal(StopReason reason)
    {
        m_Reason = reason;
        m_Reserved->cutoff = m_History.Head();
        for (auto handle : m_Members)
        {
            m_Reserved->members.push_back(*m_History.Find(handle));
        }
        m_Report.data = std::move(m_Reserved);
        m_State = WindowState::Review;
        Release();
    }

    bool MeasurementWindow::Collect(uint64_t now)
    {
        if (m_State != WindowState::Review)
        {
            if (now >= m_Plan.deadline)
            {
                Seal(StopReason::Deadline);
            }
            else if (m_State == WindowState::Collecting)
            {
                while (m_Collected < m_Members.size())
                {
                    if (m_History.Find(m_Members[m_Collected])->Pending())
                    {
                        return false;
                    }
                    ++m_Collected;
                }
                Seal(StopReason::Complete);
            }
        }
        return m_State == WindowState::Review;
    }

    MeasurementProgress MeasurementWindow::Progress() const noexcept
    {
        MeasurementProgress progress;
        for (const auto handle : m_Members)
        {
            const auto& row = *m_History.Find(handle);
            const auto missing = [](Availability state)
            { return state != Availability::Pending && state != Availability::Available; };
            progress.pending += row.Pending();
            progress.failed += !row.Eligible() ||
                               (m_Plan.requireSceneTime && missing(row.sceneGraph.state)) ||
                               (m_Plan.requireOutputTime && missing(row.outputGraph.state)) ||
                               (m_Plan.requireWork && missing(row.work.state));
        }
        return progress;
    }

    void MeasurementWindow::ConfigurationChanged()
    {
        if (m_State != WindowState::Review)
        {
            Seal(StopReason::ConfigurationChanged);
        }
    }

    void MeasurementWindow::Stop()
    {
        if (m_State != WindowState::Review)
        {
            Seal(StopReason::Stopped);
        }
    }
}
