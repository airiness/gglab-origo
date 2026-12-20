#pragma once

#include <origo/devtools/ProfileInspection.h>

#include <algorithm>
#include <cmath>

namespace origo::devtools::detail
{
    enum Track : size_t
    {
        Host,
        Cpu,
        Wait,
        Scene,
        Output,
        Requested,
        Effective,
        Dropped
    };
    constexpr size_t kTrackCount = Dropped + 1;
    // Reserve a bounded number of extra lanes without allocating during publication.
    constexpr size_t kMaxPins = 3;
    constexpr size_t kTrackCapacity = kTrackCount + kMaxPins + 1;
    constexpr size_t kAbsent = SIZE_MAX;

    [[nodiscard]] const profiling::CounterValue* OperationCounter(const profiling::Sample& sample,
                                                                  uint32_t definition);

    struct PassTarget
    {
        uint64_t scene;
        GraphRole role;
        std::string name;
        size_t occurrence;
        uint32_t kind;
        std::optional<size_t> occurrenceCount;
        std::string workload;
        bool operator==(const PassTarget&) const = default;
    };

    enum class MatchState
    {
        Unknown,
        Measured,
        Untimed,
        Missing,
        Ambiguous,
        Pending,
        NotExecuted,
        Failed
    };

    struct PassMatch
    {
        MatchState state = MatchState::Unknown;
        size_t index = kAbsent;
        double nanoseconds = 0;
    };
    [[nodiscard]] const char* DescribeMatch(MatchState state);
    [[nodiscard]] std::optional<PassTarget> IdentifyPass(const ProfileView& view, GraphRole role,
                                                         size_t index);
    [[nodiscard]] PassMatch ResolvePass(const ProfileView& view, const PassTarget& target);

    struct ProfilePoint
    {
        profiling::Handle handle;
        uint64_t step = 0;
        std::optional<uint64_t> startNs;
        std::array<double, kTrackCapacity> values{};
        std::array<profiling::Availability, kTrackCapacity> states{};
        bool sceneSubmitted = false, outputSubmitted = false, breakBefore = false;
        PassMatch match;
    };

    struct Extrema
    {
        size_t low = kAbsent, high = kAbsent, latest = kAbsent;
        bool gap = false;
    };

    struct ProfileBucket
    {
        std::array<Extrema, kTrackCapacity> tracks{};
        size_t last = kAbsent;
        [[nodiscard]] bool EndsWithValue(size_t track) const
        {
            return last != kAbsent && tracks[track].latest == last;
        }
        uint32_t coverage = 0;
        bool sceneSubmitted = false, outputSubmitted = false;
    };

    // Absolute ordinals index a bounded ring. Tree nodes keep ordinals, never borrowed samples.
    class ProfilerHistory
    {
    public:
        template <typename Reader> void Refresh(const Reader& reader);
        [[nodiscard]] size_t Tracks() const
        {
            return kTrackCount + m_Pins.size() + m_Target.has_value();
        }
        [[nodiscard]] size_t PassTrack() const { return m_Target ? Tracks() - 1 : kAbsent; }
        [[nodiscard]] const std::optional<PassTarget>& Target() const { return m_Target; }
        void TrackPass(std::optional<PassTarget> target);
        [[nodiscard]] std::span<const uint32_t> Pins() const { return m_Pins; }
        void ToggleCounter(uint32_t definition);
        [[nodiscard]] size_t First() const { return m_First; }
        [[nodiscard]] size_t End() const { return m_End; }
        [[nodiscard]] bool Empty() const { return m_First == m_End; }
        [[nodiscard]] size_t Find(profiling::Handle handle) const;
        [[nodiscard]] const ProfilePoint& At(size_t index) const
        {
            return m_Points[index % m_Points.size()];
        }
        [[nodiscard]] const ProfileBucket& Summary() const { return m_Tree[1]; }
        [[nodiscard]] bool HasHostTime() const { return !Empty() && !m_Untimed; }
        [[nodiscard]] double Coordinate(size_t index, bool time) const;
        // Half-open pixel boundaries. Empty pixels stay empty, including pauses in host time.
        void Plot(bool time, double left, double right, std::span<ProfileBucket> pixels) const;
        // Visit the disjoint tree nodes covering each pixel, including ring wrap.
        template <typename Visit>
        void VisitBuckets(bool time, double left, double right, size_t width, Visit visit) const;
        [[nodiscard]] size_t Nearest(double coordinate, bool time) const;
        [[nodiscard]] size_t Hit(const ProfileBucket& pixel, size_t track, double value) const;

    private:
        [[nodiscard]] size_t LowerBound(double coordinate, bool time) const;
        void Write(size_t index, const ProfileView& view, bool gap);
        void Update(size_t index, ProfileBucket leaf);
        void Merge(ProfileBucket& into, const ProfileBucket& from) const;

        profiling::Cursor m_Cursor{};
        std::vector<uint32_t> m_Pins;
        std::optional<PassTarget> m_Target;
        bool m_Rebuild = false;
        size_t m_First = 0, m_End = 0, m_Untimed = 0;
        std::optional<uint64_t> m_TimeOrigin;
        bool m_Break = false;
        std::vector<ProfilePoint> m_Points;
        std::vector<ProfileBucket> m_Tree;
    };

    template <typename Reader> void ProfilerHistory::Refresh(const Reader& reader)
    {
        const auto& records = reader.Records();
        // A single host read boundary covers the change pages and every borrowed source.
        // Rebuild directly from visible rows, without reserving a second frozen history.
        // Page the log with bounded stack space, independent of the retention budget.
        constexpr size_t kChangesPerRead = 32;
        std::array<profiling::Change, kChangesPerRead> changes;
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
                m_Points.resize(records.SlotCount());
                m_Tree.assign(2 * m_Points.size(), {});
                m_First = m_End = m_Untimed = 0;
                m_TimeOrigin.reset();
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
            for (const auto& change : std::span(changes).first(page.written))
            {
                const auto handle = change.handle;
                if (change.kind == profiling::ChangeKind::Missing)
                {
                    m_Break = true;
                }
                else if (change.kind == profiling::ChangeKind::Evicted)
                {
                    if (!Empty() && At(m_First).handle == handle)
                    {
                        m_Untimed -= !At(m_First).startNs;
                        Update(m_First++, {});
                    }
                }
                else if (const auto* sample = records.Find(handle))
                {
                    if (change.kind == profiling::ChangeKind::Published)
                    {
                        Write(m_End, reader.Preview(handle),
                              m_Break || (!Empty() && sample->step > At(m_End - 1).step + 1));
                        m_Untimed += !sample->host;
                        ++m_End;
                        m_Break = false;
                    }
                    else if (const auto index = Find(handle);
                             index != kAbsent && change.kind != profiling::ChangeKind::Present)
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
            for (size_t i = m_First; i < m_End; ++i)
            {
                const auto handle = At(i).handle;
                Write(i, reader.Preview(handle), At(i).breakBefore);
            }
        }
    }

    template <typename Visit>
    void ProfilerHistory::VisitBuckets(bool time, double left, double right, size_t width,
                                       Visit visit) const
    {
        const auto capacity = m_Points.size();
        auto first = LowerBound(left, time);
        for (size_t i = 0; i < width; ++i)
        {
            const auto end = LowerBound(
                std::lerp(left, right, static_cast<double>(i + 1) / static_cast<double>(width)),
                time);
            if (end > first)
            {
                const auto range = [&](size_t low, size_t high)
                {
                    for (low += capacity, high += capacity; low < high; low /= 2, high /= 2)
                    {
                        if (low % 2)
                        {
                            visit(i, m_Tree[low++]);
                        }
                        if (high % 2)
                        {
                            visit(i, m_Tree[--high]);
                        }
                    }
                };
                const auto start = first % capacity;
                const auto stop = start + end - first;
                range(start, std::min(capacity, stop));
                if (stop > capacity)
                {
                    range(0, stop - capacity);
                }
            }
            first = end;
        }
    }
}
