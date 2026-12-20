#include <origo/rendergraph/GpuTimings.h>

#include "TimingSlot.h"

#include <origo/core/DevAssert.h>
#include <origo/rhi/Device.h>

#include <algorithm>
#include <unordered_map>

namespace origo::rendergraph
{
    namespace
    {
        bool IsTerminal(rhi::RhiErrorKind kind)
        {
            return kind == rhi::RhiErrorKind::ExecutionUnknown ||
                   kind == rhi::RhiErrorKind::DeviceLost;
        }

        TimingPlan Resolve(const ExecutionPlan& graph, const TimingRequest& request,
                           uint32_t capacity)
        {
            TimingPlan plan;
            auto& decision = plan.decision;
            decision.requested = request.mode;
            decision.actual = request.mode;
            const auto reject = [&](TimingIssue issue)
            {
                decision.issue = issue;
                decision.actual =
                    request.fallback == TimingFallback::Graph ? TimingMode::Graph : TimingMode::Off;
                plan.passes.clear();
            };
            if (request.mode != TimingMode::Graph)
            {
                const auto passes = graph.GetPasses();
                std::unordered_map<std::string_view, size_t> occurrences;
                std::vector<bool> found(request.targets.size());
                for (PassIndex i = 0; i < passes.size(); ++i)
                {
                    const auto& pass = passes[i];
                    const size_t occurrence = occurrences[pass.name]++;
                    bool selected = request.mode == TimingMode::All;
                    for (size_t j = 0; j < request.targets.size(); ++j)
                    {
                        const auto& target = request.targets[j];
                        if (target.name == pass.name &&
                            (!target.occurrence || *target.occurrence == occurrence))
                        {
                            selected = true;
                            found[j] = true;
                        }
                    }
                    if (!selected)
                    {
                        continue;
                    }
                    if (plan.passes.size() >= capacity / kMarkersPerInterval - 1)
                    {
                        reject(TimingIssue::LimitExceeded);
                        break;
                    }
                    const auto begin =
                        1 + kMarkersPerInterval * static_cast<uint32_t>(plan.passes.size());
                    plan.passes.push_back(
                        {i, pass.name, occurrence, pass.kind, {begin, begin + 1}});
                }
                if (decision.actual == TimingMode::Selected)
                {
                    const auto missing = std::find(found.begin(), found.end(), false);
                    if (missing != found.end())
                    {
                        decision.missingTarget = static_cast<size_t>(missing - found.begin());
                        const auto& target = request.targets[*decision.missingTarget];
                        plan.missingName = target.name;
                        plan.missingOccurrence = target.occurrence;
                        reject(TimingIssue::MissingPass);
                    }
                }
                for (auto& pass : plan.passes)
                {
                    pass.occurrenceCount = occurrences.at(pass.name);
                }
            }
            plan.graph = {0, 1 + kMarkersPerInterval * static_cast<uint32_t>(plan.passes.size())};
            return plan;
        }

        using Measurement = std::variant<rhi::TimestampDelta, rhi::TimestampError>;

        Measurement MeasureRecording(const GpuTimingResult& result, std::optional<PassIndex> pass,
                                     std::span<rhi::TimestampDelta> bodies) noexcept
        {
            const auto& plan = result.plan;
            const auto& recording = result.recording;
            const auto& ticks = result.ticks;
            if (result.error || !result.point || ticks.size() != recording.count ||
                plan.MarkerCount() != recording.count || plan.graph.begin != 0 ||
                recording.count < kMarkersPerInterval || recording.count % kMarkersPerInterval ||
                plan.passes.size() != recording.count / kMarkersPerInterval - 1 ||
                (plan.decision.actual == TimingMode::Graph && !plan.passes.empty()))
            {
                return rhi::TimestampError::InvalidRange;
            }
            const auto measure = [&](uint32_t begin, uint32_t end)
            {
                return rhi::MeasureTimestamps(result.clock, {recording, begin, ticks[begin]},
                                              {recording, end, ticks[end]}, result.upperBoundNs);
            };
            const auto graph = measure(0, plan.graph.end);
            const auto* total = std::get_if<rhi::TimestampDelta>(&graph);
            if (!total)
            {
                return graph;
            }
            Measurement selected = rhi::TimestampError::InvalidRange;
            uint64_t previous = 0;
            for (size_t i = 0; i < plan.passes.size(); ++i)
            {
                const auto& item = plan.passes[i];
                const auto begin = 1 + kMarkersPerInterval * static_cast<uint32_t>(i);
                if (item.body.begin != begin || item.body.end != begin + 1 ||
                    (i && item.pass <= plan.passes[i - 1].pass) ||
                    (plan.decision.actual == TimingMode::All && item.pass != i))
                {
                    return rhi::TimestampError::InvalidRange;
                }
                // Compare exact offsets from the same origin, even across a counter wrap.
                const auto offset = measure(0, begin);
                const auto* start = std::get_if<rhi::TimestampDelta>(&offset);
                if (!start)
                {
                    return offset;
                }
                const auto duration = measure(begin, begin + 1);
                const auto* body = std::get_if<rhi::TimestampDelta>(&duration);
                if (!body)
                {
                    return duration;
                }
                if (start->ticks < previous || start->ticks > total->ticks ||
                    body->ticks > total->ticks - start->ticks)
                {
                    return rhi::TimestampError::InvalidRange;
                }
                previous = start->ticks + body->ticks;
                if (!bodies.empty())
                {
                    bodies[i] = *body;
                }
                if (pass == item.pass)
                {
                    selected = duration;
                }
            }
            return pass ? selected : graph;
        }
    }

    Measurement GpuTimingResult::Measure(std::optional<PassIndex> pass) const noexcept
    {
        return MeasureRecording(*this, pass, {});
    }

    Measurement GpuTimingResult::MeasureAll(std::span<rhi::TimestampDelta> bodies) const noexcept
    {
        if (bodies.size() != plan.passes.size())
        {
            return rhi::TimestampError::InvalidRange;
        }
        return MeasureRecording(*this, {}, bodies);
    }

    GpuTimings::GpuTimings(rhi::Device& device, TimingBudget budget)
        : m_Device(device), m_Budget(budget)
    {
    }

    GpuTimings::~GpuTimings()
    {
        ORIGO_DEV_ASSERT(!m_Pending || m_Fault || m_Stopped);
        ORIGO_DEV_ASSERT(std::ranges::none_of(m_Pages, [](const auto& slot)
                                              { return slot->result && !slot->result->point; }));
    }

    std::variant<detail::TimingSlot*, rhi::RhiError> GpuTimings::Reserve(const ExecutionPlan& plan,
                                                                         TimingRequest& request)
    {
        using Reservation = std::variant<detail::TimingSlot*, rhi::RhiError>;
        auto& decision = request.decision;
        decision = {request.mode};
        const auto reject = [&](TimingIssue issue) -> Reservation
        {
            decision.actual = TimingMode::Off;
            decision.issue = issue;
            if (issue != TimingIssue::MissingPass)
            {
                decision.missingTarget.reset();
            }
            if (request.fallback == TimingFallback::Skip)
            {
                return nullptr;
            }
            return rhi::RhiError{"reserve timings", "unavailable"};
        };
        if (request.mode == TimingMode::Off)
        {
            return nullptr;
        }
        if (m_Fault)
        {
            decision.issue = TimingIssue::Backend;
            return rhi::RhiError{"reserve timings", "timing pool quarantined", {}, *m_Fault};
        }
        if (m_Stopped)
        {
            return reject(TimingIssue::Stopped);
        }
        auto& queue = m_Device.GetGraphicsQueue();
        try
        {
            auto probe = queue.GetTimestampCapabilities();
            if (auto* error = std::get_if<rhi::RhiError>(&probe))
            {
                if (IsTerminal(error->kind))
                {
                    m_Fault = error->kind;
                    decision.issue = TimingIssue::Backend;
                    return std::move(*error);
                }
                return reject(TimingIssue::Backend);
            }
            const auto clock = std::get<rhi::TimestampCapabilities>(probe);
            if (clock.Support() != rhi::TimestampSupport::Supported)
            {
                decision.unsupportedClock = clock.Support();
                return reject(TimingIssue::Unsupported);
            }
            const auto capacity = m_Budget.markersPerPage;
            const uint64_t pageBytes = static_cast<uint64_t>(capacity) * sizeof(uint64_t);
            if (capacity < kMarkersPerInterval || capacity > clock.maxCount ||
                pageBytes > m_Budget.resultBytes || !m_Budget.pages || !m_Budget.pendingGroups)
            {
                return reject(TimingIssue::LimitExceeded);
            }
            auto resolved = Resolve(plan, request, capacity);
            decision = resolved.decision;
            if (decision.actual == TimingMode::Off)
            {
                return reject(decision.issue);
            }
            if (m_Pending >= m_Budget.pendingGroups)
            {
                return reject(TimingIssue::Busy);
            }
            auto available =
                std::ranges::find_if(m_Pages, [](const auto& slot) { return !slot->result; });
            if (available == m_Pages.end())
            {
                if (m_Pages.size() >= m_Budget.pages ||
                    m_Pages.size() >= m_Budget.resultBytes / pageBytes)
                {
                    return reject(TimingIssue::Busy);
                }
                auto page = m_Device.CreateTimestampPage(queue, capacity);
                if (auto* error = std::get_if<rhi::RhiError>(&page))
                {
                    decision = {request.mode, TimingMode::Off, TimingIssue::Backend};
                    if (IsTerminal(error->kind))
                    {
                        m_Fault = error->kind;
                        return std::move(*error);
                    }
                    return reject(TimingIssue::Backend);
                }
                m_Pages.push_back(std::make_unique<detail::TimingSlot>(
                    *this, std::get<rhi::TimestampPage>(std::move(page))));
                available = m_Pages.end() - 1;
            }
            // Publish only after all metadata and the independent delivery have storage.
            auto result = std::make_unique<GpuTimingResult>();
            result->clock = clock;
            result->plan = std::move(resolved);
            result->ticks.resize(result->plan.MarkerCount());
            auto* slot = available->get();
            slot->result = std::move(result);
            ++m_Pending;
            return slot;
        }
        catch (const std::bad_alloc&)
        {
            return reject(TimingIssue::AllocationFailed);
        }
    }

    std::optional<rhi::RhiError> detail::TimingSlot::Begin(rhi::CommandList& list)
    {
        auto begun = list.BeginTimestamps(page, result->plan.MarkerCount());
        if (auto* error = std::get_if<rhi::RhiError>(&begun))
        {
            return std::move(*error);
        }
        result->recording = std::get<rhi::TimestampRecording>(begun);
        return list.WriteTimestamp(result->recording, result->plan.graph.begin);
    }

    void detail::TimingSlot::Submit(rhi::SyncPoint point, ExecutionKey key) noexcept
    {
        result->point = point;
        result->key = key;
    }

    void detail::TimingSlot::Cancel(std::optional<rhi::RhiErrorKind> fault) noexcept
    {
        if (fault)
        {
            pool.m_Fault = fault;
        }
        result.reset();
        --pool.m_Pending;
    }

    std::unique_ptr<GpuTimingResult> GpuTimings::Poll()
    {
        using namespace std::chrono;
        auto& queue = m_Device.GetGraphicsQueue();
        // All pages use this queue. A later point cannot complete ahead of the oldest.
        // Prefer submission order so a hot, repeatedly reused slot never starves older results.
        detail::TimingSlot* slot = nullptr;
        for (auto& candidate : m_Pages)
        {
            if (candidate->result && candidate->result->point &&
                (!slot || candidate->result->point->GetValue() < slot->result->point->GetValue()))
            {
                slot = candidate.get();
            }
        }
        if (!slot)
        {
            return {};
        }
        auto& result = *slot->result;
        if (!m_Fault)
        {
            m_Fault = m_Device.GetFaultKind();
        }
        if (!m_Fault)
        {
            auto status = queue.Query(*result.point);
            if (const auto* error = std::get_if<rhi::RhiError>(&status))
            {
                // A failed probe proves neither completion nor loss of the submission.
                // Keep the page leased until a later poll can establish completion.
                if (!IsTerminal(error->kind))
                {
                    return {};
                }
                m_Fault = error->kind;
            }
            else if (std::get<rhi::CompletionStatus>(status) != rhi::CompletionStatus::Completed)
            {
                return {};
            }
        }
        if (m_Fault)
        {
            result.error = m_Fault;
        }
        else
        {
            const auto elapsed = steady_clock::now() - slot->started;
            result.upperBoundNs = static_cast<uint64_t>(ceil<nanoseconds>(elapsed).count());
            try
            {
                auto read = queue.TryReadTimestamps(slot->page, result.recording, *result.point,
                                                    result.ticks);
                if (const auto* error = std::get_if<rhi::RhiError>(&read))
                {
                    result.error = error->kind;
                    if (IsTerminal(error->kind))
                    {
                        m_Fault = error->kind;
                    }
                }
                else if (std::get<rhi::CompletionStatus>(read) != rhi::CompletionStatus::Completed)
                {
                    return {};
                }
            }
            catch (const std::bad_alloc&)
            {
                m_Fault = m_Device.GetFaultKind();
                result.error = m_Fault.value_or(rhi::RhiErrorKind::Backend);
            }
        }
        if (result.error)
        {
            result.ticks.clear();
        }
        --m_Pending;
        return std::move(slot->result);
    }
}
