#pragma once

#include <origo/devtools/ProfileInspection.h>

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
    constexpr size_t TrackCount = Dropped + 1;
    // Reserve a bounded number of extra lanes without allocating during publication.
    constexpr size_t kMaxPins = 3;
    constexpr size_t kTrackCapacity = TrackCount + kMaxPins + 1;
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
        uint32_t coverage = 0;
        bool sceneSubmitted = false, outputSubmitted = false;
    };

    struct RefreshCounts
    {
        size_t changes = 0, points = 0, nodes = 0;
        bool rebuilt = false;
    };

    // Absolute ordinals index a bounded ring. Tree nodes keep ordinals, never borrowed samples.
    class ProfilerHistory
    {
    public:
        void Refresh(const ProfileInspection& reader);
        [[nodiscard]] size_t Tracks() const
        {
            return TrackCount + m_Pins.size() + m_Target.has_value();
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
        [[nodiscard]] RefreshCounts Counts() const { return m_Counts; }
        [[nodiscard]] bool HasHostTime() const { return !Empty() && !m_Untimed; }
        [[nodiscard]] double Coordinate(size_t index, bool time) const;
        // Half-open pixel boundaries. Empty pixels stay empty, including pauses in host time.
        void Plot(bool time, double left, double right, std::span<ProfileBucket> pixels);
        [[nodiscard]] size_t Nearest(double coordinate, bool time) const;
        [[nodiscard]] size_t Hit(const ProfileBucket& pixel, size_t track, double value) const;

    private:
        [[nodiscard]] size_t LowerBound(double coordinate, bool time) const;
        void Write(size_t index, const ProfileView& view, bool gap);
        void Update(size_t index, ProfileBucket leaf);
        void Merge(ProfileBucket& into, const ProfileBucket& from) const;
        void Accumulate(ProfileBucket& into, size_t begin, size_t end);

        profiling::Cursor m_Cursor{};
        std::vector<uint32_t> m_Pins;
        std::optional<PassTarget> m_Target;
        bool m_Rebuild = false;
        size_t m_First = 0, m_End = 0, m_Untimed = 0;
        bool m_Break = false;
        std::vector<ProfilePoint> m_Points;
        std::vector<ProfileBucket> m_Tree;
        RefreshCounts m_Counts;
    };
}
