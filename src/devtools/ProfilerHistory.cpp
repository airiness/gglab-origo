#include "ProfilerHistory.h"

#include <algorithm>
#include <cmath>

namespace origo::devtools::detail
{
    namespace p = profiling;
    using State = p::Availability;

    const p::CounterValue* OperationCounter(const p::Sample& sample, uint32_t definition)
    {
        const p::CounterValue* value = nullptr;
        for (const auto& counter : std::span(sample.counters).first(sample.counterCount))
        {
            if (counter.definition == definition)
            {
                if (value || counter.scope != p::kNoScope)
                {
                    return nullptr; // Never join repeated or differently scoped instances.
                }
                value = &counter.value;
            }
        }
        return value;
    }

    void ProfilerHistory::ToggleCounter(uint32_t definition)
    {
        if (!std::erase(m_Pins, definition))
        {
            if (m_Pins.size() == kMaxPins)
            {
                return;
            }
            m_Pins.push_back(definition);
        }
        m_Rebuild = true;
    }

    void ProfilerHistory::TrackPass(std::optional<PassTarget> target)
    {
        m_Target = std::move(target);
        m_Rebuild = true;
    }

    void ProfilerHistory::Write(size_t index, const ProfileView& view, bool gap)
    {
        const auto& sample = *view.sample;
        ++m_Counts.points;
        auto& point = m_Points[index % m_Points.size()];
        point = {};
        point.handle = view.handle;
        point.step = sample.step;
        point.breakBefore = gap;
        point.sceneSubmitted = sample.sceneGraph.id.point != 0;
        point.outputSubmitted = sample.outputGraph.id.point != 0;
        constexpr double kNsPerMs = 1'000'000;
        if (sample.host)
        {
            point.startNs = sample.host->startNs;
            if (sample.host->intervalNs)
            {
                point.values[Host] = static_cast<double>(*sample.host->intervalNs) / kNsPerMs;
                point.states[Host] = State::Available;
            }
            point.values[Wait] = static_cast<double>(sample.host->eventWait.nanoseconds) / kNsPerMs;
            point.states[Wait] = State::Available;
        }
        if (sample.scopeCount)
        {
            const auto ticks = sample.scopes.front().ElapsedTicks();
            if (ticks && sample.ticksPerSecond && sample.scopes.front().parent == p::kNoScope)
            {
                point.values[Cpu] =
                    static_cast<double>(*ticks) * 1000 / static_cast<double>(sample.ticksPerSecond);
                point.states[Cpu] = State::Available;
            }
            else
            {
                point.states[Cpu] = State::FailedValidation;
            }
        }
        point.values[Scene] = sample.sceneGraph.graph.nanoseconds / kNsPerMs;
        point.values[Output] = sample.outputGraph.graph.nanoseconds / kNsPerMs;
        point.states[Scene] = sample.sceneGraph.state;
        point.states[Output] = sample.outputGraph.state;
        point.values[Requested] = sample.work.requested;
        point.values[Effective] = sample.work.effective;
        point.values[Dropped] = sample.work.dropped;
        point.states[Requested] = point.states[Effective] = point.states[Dropped] =
            sample.work.state;

        for (size_t i = 0; i < m_Pins.size(); ++i)
        {
            const auto* value = OperationCounter(sample, m_Pins[i]);
            if (value)
            {
                const auto track = TrackCount + i;
                std::visit(
                    [&](auto v)
                    {
                        if constexpr (!std::is_same_v<decltype(v), p::Unavailable>)
                        {
                            point.values[track] = static_cast<double>(v);
                            point.states[track] = std::isfinite(point.values[track])
                                                      ? State::Available
                                                      : State::FailedValidation;
                        }
                    },
                    *value);
            }
        }
        if (m_Target)
        {
            point.match = ResolvePass(view, *m_Target);
            point.values[PassTrack()] = point.match.nanoseconds / kNsPerMs;
            point.states[PassTrack()] = point.match.state == MatchState::Measured ? State::Available
                                        : point.match.state == MatchState::Pending
                                            ? State::Pending
                                            : State::NotSelected;
        }
        ProfileBucket leaf;
        leaf.sceneSubmitted = point.sceneSubmitted;
        leaf.outputSubmitted = point.outputSubmitted;
        for (size_t t = 0; t < Tracks(); ++t)
        {
            auto& range = leaf.tracks[t];
            const auto state = point.states[t];
            leaf.coverage |= 1u << static_cast<unsigned>(state);
            if (state == State::Available)
            {
                range.low = range.high = range.latest = index;
            }
            range.gap = gap || state != State::Available;
        }
        Update(index, leaf);
    }

    void ProfilerHistory::Merge(ProfileBucket& into, const ProfileBucket& from) const
    {
        into.coverage |= from.coverage;
        into.sceneSubmitted |= from.sceneSubmitted;
        into.outputSubmitted |= from.outputSubmitted;
        for (size_t t = 0; t < Tracks(); ++t)
        {
            auto& a = into.tracks[t];
            const auto& b = from.tracks[t];
            a.gap |= b.gap;
            if (b.latest == kAbsent)
            {
                continue;
            }
            if (a.latest == kAbsent || At(b.low).values[t] < At(a.low).values[t])
            {
                a.low = b.low;
            }
            if (a.latest == kAbsent || At(b.high).values[t] > At(a.high).values[t])
            {
                a.high = b.high;
            }
            if (a.latest == kAbsent || a.latest < b.latest)
            {
                a.latest = b.latest;
            }
        }
    }

    void ProfilerHistory::Update(size_t index, ProfileBucket leaf)
    {
        const auto capacity = m_Points.size();
        auto node = capacity + index % capacity;
        m_Tree[node] = leaf;
        while (node > 1)
        {
            node /= 2;
            m_Tree[node] = m_Tree[node * 2];
            Merge(m_Tree[node], m_Tree[node * 2 + 1]);
        }
    }

    size_t ProfilerHistory::Find(p::Handle handle) const
    {
        size_t first = m_First, end = m_End;
        while (first < end)
        {
            const auto mid = first + (end - first) / 2;
            if (At(mid).handle.key.operation < handle.key.operation)
            {
                first = mid + 1;
            }
            else
            {
                end = mid;
            }
        }
        return first < m_End && At(first).handle == handle ? first : kAbsent;
    }

    void ProfilerHistory::Refresh(const ProfileInspection& reader)
    {
        const auto& records = reader.Records();
        m_Counts = {};
        // A single host read boundary covers the change pages and every borrowed source.
        // Rebuild directly from visible rows, without reserving a second frozen history.
        std::array<p::Change, 32> changes;
        while (m_Cursor != records.Head())
        {
            const auto page = records.Read(m_Cursor, changes);
            if (page.stale || page.gap)
            {
                if (page.stale)
                {
                    m_Pins.clear();
                    m_Target.reset();
                }
                m_Rebuild = false;
                m_Counts.rebuilt = true;
                m_Points.resize(records.SlotCount());
                m_Tree.assign(2 * m_Points.size(), {});
                m_First = m_End = m_Untimed = 0;
                m_Break = false;
                for (size_t i = 0; i < records.Size(); ++i)
                {
                    const auto handle = records.At(i);
                    const auto& sample = *records.Find(handle);
                    Write(i, reader.Preview(handle), i && sample.step > At(i - 1).step + 1);
                    m_Untimed += !sample.host;
                    ++m_End;
                }
                m_Cursor = page.cutoff;
                return;
            }
            m_Counts.changes += page.written;
            for (const auto& change : std::span(changes).first(page.written))
            {
                const auto handle = change.handle;
                if (change.kind == p::ChangeKind::Missing)
                {
                    m_Break = true;
                }
                else if (change.kind == p::ChangeKind::Evicted)
                {
                    if (!Empty() && At(m_First).handle == handle)
                    {
                        m_Untimed -= !At(m_First).startNs;
                        Update(m_First++, {});
                    }
                }
                else if (const auto* sample = records.Find(handle))
                {
                    if (change.kind == p::ChangeKind::Published)
                    {
                        Write(m_End, reader.Preview(handle),
                              m_Break || (!Empty() && sample->step > At(m_End - 1).step + 1));
                        m_Untimed += !sample->host;
                        ++m_End;
                        m_Break = false;
                    }
                    else if (const auto index = Find(handle);
                             index != kAbsent && change.kind != p::ChangeKind::Present)
                    {
                        Write(index, reader.Preview(handle), At(index).breakBefore);
                    }
                }
            }
            m_Cursor = page.next;
        }
        // Consume concurrent evictions first. A pin edit must preserve the visible ordinals,
        // the user's zoom and breaks caused by a rejected publication.
        if (m_Rebuild)
        {
            m_Rebuild = false;
            m_Counts.rebuilt = true;
            for (size_t i = m_First; i < m_End; ++i)
            {
                const auto handle = At(i).handle;
                Write(i, reader.Preview(handle), At(i).breakBefore);
            }
        }
    }

    double ProfilerHistory::Coordinate(size_t index, bool time) const
    {
        return time ? static_cast<double>(*At(index).startNs) : static_cast<double>(index);
    }

    size_t ProfilerHistory::LowerBound(double coordinate, bool time) const
    {
        if (!time)
        {
            return static_cast<size_t>(std::clamp(
                std::ceil(coordinate), static_cast<double>(m_First), static_cast<double>(m_End)));
        }
        size_t first = m_First, end = m_End;
        while (first < end)
        {
            const auto mid = first + (end - first) / 2;
            if (Coordinate(mid, true) < coordinate)
            {
                first = mid + 1;
            }
            else
            {
                end = mid;
            }
        }
        return first;
    }

    size_t ProfilerHistory::Nearest(double coordinate, bool time) const
    {
        const auto next = LowerBound(coordinate, time);
        if (next == m_First)
        {
            return m_First;
        }
        return next == m_End ||
                       coordinate - Coordinate(next - 1, time) < Coordinate(next, time) - coordinate
                   ? next - 1
                   : next;
    }

    size_t ProfilerHistory::Hit(const ProfileBucket& pixel, size_t track, double value) const
    {
        const auto& range = pixel.tracks[track];
        if (range.low == kAbsent)
        {
            return kAbsent;
        }
        return std::abs(At(range.high).values[track] - value) <
                       std::abs(At(range.low).values[track] - value)
                   ? range.high
                   : range.low;
    }

    void ProfilerHistory::Accumulate(ProfileBucket& into, size_t begin, size_t end)
    {
        const auto add = [&](size_t node)
        {
            ++m_Counts.nodes;
            Merge(into, m_Tree[node]);
        };
        for (begin += m_Points.size(), end += m_Points.size(); begin < end; begin /= 2, end /= 2)
        {
            if (begin % 2)
            {
                add(begin++);
            }
            if (end % 2)
            {
                add(--end);
            }
        }
    }

    void ProfilerHistory::Plot(bool time, double left, double right,
                               std::span<ProfileBucket> pixels)
    {
        const auto capacity = m_Points.size();
        auto first = LowerBound(left, time);
        for (size_t i = 0; i < pixels.size(); ++i)
        {
            auto& pixel = pixels[i];
            pixel = {};
            const auto end = LowerBound(
                std::lerp(left, right,
                          static_cast<double>(i + 1) / static_cast<double>(pixels.size())),
                time);
            if (end > first)
            {
                const auto start = first % capacity;
                const auto stop = start + end - first;
                Accumulate(pixel, start, std::min(capacity, stop));
                if (stop > capacity)
                {
                    Accumulate(pixel, 0, stop - capacity);
                }
            }
            first = end;
        }
    }
}
